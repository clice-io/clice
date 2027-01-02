module clice;

import :command.search_config;
import :feature.code_actions;
import :feature.code_completion;
import :feature.counterparts;
import :feature.query;
import :feature.protocol;
import :feature.rename;
import :feature.signature_help;
import :server.client;
import :server.extension;
import :server.master;
import :server.served_project;
import :support.json;
import :syntax.include_resolver;
import :syntax.source_text;
import :vfs.dir_cache;
import :vfs.file_system;
import :worker.protocol;

namespace clice {

namespace {

/// A request the server cannot carry out, and why.
ipc::Error request_failed(std::string message) {
    return ipc::Error{static_cast<protocol::integer>(protocol::LSPErrorCodes::RequestFailed),
                      std::move(message)};
}

/// Fold versioned document changes into the plain `changes` map for a
/// client without documentChanges support.
void unversion(protocol::WorkspaceEdit& edit) {
    if(!edit.document_changes) {
        return;
    }
    std::map<protocol::DocumentUri, std::vector<protocol::TextEdit>> changes;
    for(auto& change: *edit.document_changes) {
        auto* document = std::get_if<protocol::TextDocumentEdit>(&change);
        if(!document) {
            continue;
        }
        auto& edits = changes[document->text_document.uri];
        for(auto& text_edit: document->edits) {
            if(auto* plain = std::get_if<protocol::TextEdit>(&text_edit)) {
                edits.push_back(std::move(*plain));
            }
        }
    }
    edit.changes = std::move(changes);
    edit.document_changes.reset();
}

/// A source action running `command` with `params`, the parameters of the
/// request it stands for.
template <typename Params>
protocol::CodeAction source_action(std::string title,
                                   std::string_view kind,
                                   std::string_view command,
                                   const Params& params) {
    auto argument = codec::dyn::to_dyn<ipc::lsp_format>(params);
    assert(argument && "the parameters of a request encode");
    return {
        .title = title,
        .kind = protocol::CodeActionKind(kind),
        .command = protocol::Command{.title = std::move(title),
                                     .command = std::string(command),
                                     .arguments = std::vector{std::move(*argument)}},
    };
}

/// Source actions switching the context the document at `uri` compiles
/// under, for an editor whose only UI for it is its code action menu (Zed,
/// Helix): every other context of the listing's first page, and the
/// automatic one while the user's choice (`current`) is in force; none
/// when the listing offers no choice.
std::vector<protocol::CodeAction> context_actions(llvm::StringRef uri,
                                                  const ext::CurrentContextResult& current,
                                                  const ext::QueryContextResult& listing) {
    std::vector<protocol::CodeAction> actions;
    if(listing.total <= 1 && current.automatic) {
        return actions;
    }
    for(auto& item: listing.contexts) {
        if(current.context && item.uri == current.context->uri &&
           item.occurrence == current.context->occurrence &&
           item.command_hash == current.context->command_hash) {
            continue;
        }
        auto title = item.uri == uri ? std::format("Compile with the command {}", item.label)
                                     : std::format("Compile as included by {}", item.label);
        actions.push_back(source_action(std::move(title),
                                        context_action_kind,
                                        switch_context_command,
                                        ext::SwitchContextParams{.uri = uri.str(),
                                                                 .context_uri = item.uri,
                                                                 .occurrence = item.occurrence,
                                                                 .command_hash = item.command_hash,
                                                                 .epoch = listing.epoch}));
    }
    if(!current.automatic) {
        actions.push_back(source_action("Compile in the context clice picks",
                                        context_action_kind,
                                        reset_context_command,
                                        ext::ResetContextParams{.uri = uri.str()}));
    }
    return actions;
}

/// Source actions choosing every other build configuration for the next
/// start.
std::vector<protocol::CodeAction> configuration_actions(llvm::StringRef uri,
                                                        const ext::ListConfigurationsResult& list) {
    std::vector<protocol::CodeAction> actions;
    auto next = list.selected.empty() ? list.active : list.selected;
    for(auto& name: list.configurations) {
        if(name != next) {
            actions.push_back(
                source_action(std::format("Use build configuration {} from the next start", name),
                              configuration_action_kind,
                              switch_configuration_command,
                              ext::SwitchConfigurationParams{.name = name, .uri = uri.str()}));
        }
    }
    return actions;
}

/// `use` handed the scope of a rename from `self`, a document of `served`
/// (feature::RenameScope): the project's sources, or the document alone when
/// no folder holds it; a file open in any project read as the editor holds
/// it.
template <typename Use>
auto with_rename_scope(MasterServer& server, ServedProject& served, Fid self, Use use) {
    auto& project = served.project;
    bool outside_folders = project.root.empty();
    auto sources = project.editable_files();
    llvm::StringRef self_path = project.file_table.resolve(self);
    auto editable = [&](llvm::StringRef file) {
        return outside_folders ? file == self_path : sources.editable(file);
    };
    auto read = [&](llvm::StringRef file) -> std::optional<std::string> {
        auto id = project.file_table.find(Spelling::absolute(file));
        if(auto open = id ? server.find_session(*id) : nullptr) {
            return open->text().str();
        }
        auto text = vfs::read_text(file);
        return text ? std::optional(std::move(*text)) : std::nullopt;
    };
    return use(feature::RenameScope{
        .editable = editable,
        .read = read,
        .outside_folders = outside_folders,
    });
}

/// Whole-document formatting, or a range's, on a stateless worker. Pauses
/// background indexing for the request's span.
async::task<codec::raw_value, ipc::Error> format_document(std::shared_ptr<ServedProject> project,
                                                          Ticket ticket,
                                                          std::optional<protocol::Range> range,
                                                          async::cancellation_token token,
                                                          PositionEncoding encoding) {
    auto pause = ScopedPause(project->project.background_index);
    auto result = co_await project->format(ticket, range, token).or_fail();
    if(!result) {
        co_return codec::raw_value{"null"};
    }
    if(!result->error.empty()) {
        co_await async::fail(request_failed(std::move(result->error)));
    }
    auto edits = feature::to_protocol(result->edits, ticket.session->positions(), encoding);
    assert(edits && "the edits are of the text the ticket was taken on");
    co_return to_raw(*edits);
}

struct ActionResolver {
    ActionResolver(MasterServer& server, ServedProject& project, Fid path_id) :
        server(server), project(project), files(project.project.file_table), path_id(path_id),
        shown(files.display(path_id)), host(project.host_of(path_id)),
        query(project.editing_query()), scope(files.dirs) {}

    /// How the other files the actions edit show, and format: a closed
    /// one as the build spells it.
    feature::OtherFile other(llvm::StringRef identity) {
        auto file = files.intern(Spelling::absolute(identity));
        auto display = files.display(file);
        auto style = server.find_session(file) ? display : files.spelling(file).str();
        return {.shown = std::move(display), .style_path = std::move(style)};
    }

    std::vector<feature::ModuleUnit> module_units(llvm::StringRef module) {
        feature::query::Context context{
            .query = query,
            .root = project.project.root,
            .documentation = project.project.settings.documentation,
        };
        return feature::module_units(context,
                                     project.project.dep_graph,
                                     project.project.members(),
                                     path_id,
                                     module);
    }

    SourceText* text_of(Fid file) {
        if(auto open = server.find_session(file)) {
            return &project.text_of(*open);
        }
        auto read = vfs::read_text(files.display(file));
        if(!read) {
            return nullptr;
        }
        auto& text = disk_texts.emplace_back(std::move(*read));
        text.set_dialect(project.dialect(file));
        return &text;
    }

    bool has_std_module(llvm::StringRef module) const {
        // Only offer toolchain-discovered `std` / `std.compat` when
        // the project already uses them: otherwise a module unit
        // that intentionally uses `#include` (or defines its own
        // `std.cppm` in the CDB) stays on its own headers/modules.
        return !project.project.external_std_modules.empty() &&
               ranges::contains(project.std_module_candidates(path_id),
                                module,
                                &std::pair<std::string, Fid>::first);
    }

    std::optional<std::string> include_argument(Fid header, bool exclude_toolchain) {
        if(!arguments) {
            search = project.search_of(path_id);
            arguments.emplace(files,
                              project.project.dep_graph,
                              path_id,
                              *search,
                              scope,
                              project.project.settings.include_delimiters);
        }
        return arguments->of(header, exclude_toolchain);
    }

    std::optional<feature::EditedFile> edited_file(llvm::StringRef identity) {
        auto file = files.intern(Spelling::absolute(identity));
        auto* text = text_of(file);
        if(!text) {
            return std::nullopt;
        }
        auto open = server.find_session(file);
        return feature::EditedFile{
            .document = {.uri = feature::to_uri(files.display(file)),
                         .version = open ? std::optional(open->version) : std::nullopt},
            .text = text,
        };
    }

    std::vector<feature::ResolvedAction> resolve(std::vector<feature::CodeAction> actions,
                                                 llvm::ArrayRef<protocol::CodeActionKind> only,
                                                 llvm::StringRef content,
                                                 bool check_pending,
                                                 const feature::RenameScope* rename_scope) {
        // A change of signature is measured against the focus file as
        // its shard read it, before the edit.
        auto before_edit = query.closing(path_id);
        return feature::resolve_actions(
            std::move(actions),
            only,
            {
                .query = &query,
                .before_edit = rename_scope ? &before_edit : nullptr,
                .files = &files,
                .scope = rename_scope,
                .graph = &project.project.dep_graph,
                .file = path_id,
                .path = shown,
                .content = content,
                .host = host,
                .module_units = [this](llvm::StringRef module) { return module_units(module); },
                .other = [this](llvm::StringRef identity) { return other(identity); },
                .has_std_module = [this](llvm::StringRef module) { return has_std_module(module); },
                .include_argument =
                    [this](Fid header, bool exclude_toolchain) {
                        return include_argument(header, exclude_toolchain);
                    },
                .units_pending = check_pending && project.project.units_pending([this](Fid unit) {
                    return query.serving(unit).has_value();
                }),
                .text_of = [this](Fid file) { return text_of(file); },
            });
    }

    std::vector<protocol::CodeAction> to_protocol(std::vector<feature::CodeAction> actions,
                                                  llvm::ArrayRef<protocol::CodeActionKind> only,
                                                  const Session& session,
                                                  llvm::StringRef path,
                                                  std::optional<int> version,
                                                  PositionEncoding encoding) {
        bool asks_uses = ranges::any_of(actions, [](const feature::CodeAction& action) {
            return action.index && std::holds_alternative<feature::UsesRequest>(*action.index);
        });
        bool changes_signature = ranges::any_of(actions, [](const feature::CodeAction& action) {
            return action.index && std::holds_alternative<feature::SignatureRequest>(*action.index);
        });
        bool check_pending = asks_uses || changes_signature;
        auto resolved =
            changes_signature
                ? with_rename_scope(server,
                                    project,
                                    path_id,
                                    [&](const feature::RenameScope& rename_scope) {
                                        return resolve(std::move(actions),
                                                       only,
                                                       session.text(),
                                                       check_pending,
                                                       &rename_scope);
                                    })
                : resolve(std::move(actions), only, session.text(), check_pending, nullptr);
        return feature::to_protocol(
            std::move(resolved),
            session.positions(),
            encoding,
            {.uri = feature::to_uri(path), .version = version},
            [this](llvm::StringRef identity) { return edited_file(identity); });
    }

    MasterServer& server;

    ServedProject& project;

    FileTable& files;

    Fid path_id;

    std::string shown;

    Fid host;

    index::IndexQuery query;

    std::optional<SearchConfig> search;

    vfs::Scope scope;

    std::optional<feature::IncludeArguments> arguments;

    /// The other files the actions edit or read, as they are now.
    std::deque<SourceText> disk_texts;
};

NavigationReply prepare_rename(MasterServer& server,
                               ServedProject& project,
                               Fid path_id,
                               const index::IndexQuery::Cursor& cursor,
                               PositionEncoding encoding) {
    auto renamed = feature::rename_at(project.query(), cursor);
    if(!renamed) {
        return std::unexpected(request_failed(std::move(renamed.error())));
    }
    // Outside every folder, a rename's plan is one file's:
    // a change it would make elsewhere refuses it before a
    // name is typed.
    if(project.project.root.empty()) {
        auto refused =
            with_rename_scope(server, project, path_id, [&](const feature::RenameScope& scope) {
                return feature::outside_refusal(project.editing_query(),
                                                project.project.file_table,
                                                renamed->target,
                                                scope);
            });
        if(refused) {
            return std::unexpected(request_failed(std::move(*refused)));
        }
    }
    return to_raw(protocol::PrepareRenamePlaceholder{
        .range = feature::to_range(renamed->token, encoding),
        .placeholder = renamed->target.symbol.symbol.name,
    });
}

}  // namespace

void LSPClient::register_editing() {
    // Code completion. Serves preamble contexts (include/import) locally
    // from the include graph and module map; asks a stateless worker for
    // ordinary code completion. Pauses background indexing for the
    // request's span. Space-triggered requests are only answered for import
    // contexts.
    on_document<protocol::CompletionParams>([this](RequestContext& ctx,
                                                   const auto& params,
                                                   ResolvedDoc document) -> RawResult {
        auto& [path, path_id, served, version, dispatched] = document;
        auto& session = dispatched.session;
        auto& project = *served;
        // The task starts once the messages read with the request are
        // dispatched: a $/cancelRequest among them (rapid-fire completions
        // cancel and re-issue as the user types) keeps it from starting, and
        // an edit arrives before the offset and completion context are
        // computed, so the synchronous include scan below never serves
        // candidates or ranges for a buffer that no longer exists. Unlike the
        // whole-document features, such an edit is served, not refused: the
        // ticket is taken here, and the client filters candidates against
        // whatever it typed meanwhile.
        //
        // Those messages may also have closed the document, replaced it with
        // a reopen, or moved it to another project: the request belongs to
        // the buffer this project served.
        if(!project.owns(*session)) {
            co_await async::fail(content_modified());
        }
        auto ticket = Ticket::take(session);
        // Asking for code completion is edit intent: the document is
        // compiled from now on (a no-op when it already is or under
        // readonly = "on").
        project.start_compiling(path_id);
        auto pause = ScopedPause(project.project.background_index);

        auto& settings = project.project.settings;
        auto encoding = server.position_encoding;
        auto answer = feature::code_complete({
            .file = path_id,
            .source = project.text_of(*session),
            .params = params,
            .encoding = encoding,
            .options = settings.code_completion,
            .client = completion_client,
            .graph = project.project.dep_graph,
            .search = [&] { return project.search_of(path_id); },
            .declared_module =
                [&](llvm::StringRef text) { return project.declared_module(path_id, text); },
            .open_units =
                [&] {
                    std::vector<feature::OpenUnit> open;
                    for(const auto& [file, opened]: server.documents) {
                        if(file != path_id && opened.owner == &project &&
                           project.project.is_unit(file)) {
                            open.push_back({.file = file, .text = opened.session->text()});
                        }
                    }
                    return open;
                },
            .std_modules = [&] { return project.std_module_candidates(path_id); },
            .query = project.query(),
            .documentation = settings.documentation,
        });
        if(std::holds_alternative<feature::NoCompletion>(answer)) {
            co_return codec::raw_value{"[]"};
        }
        if(auto* list = std::get_if<protocol::CompletionList>(&answer)) {
            co_return to_raw(*list);
        }
        auto& compile = std::get<feature::CompileCompletion>(answer);
        auto result =
            co_await project
                .stateless_request(ticket,
                                   feature::RequestKind::Completion,
                                   session->positions().offset_clamped(params.position, encoding),
                                   worker::CompletionParams{
                                       .client = completion_client,
                                       .encoding = encoding,
                                       .names = compile,
                                   },
                                   ctx.cancellation)
                .or_fail();
        if(!result.include) {
            co_return std::move(result.list);
        }

        protocol::CompletionList list;
        [[maybe_unused]] auto decoded = json::from_string<ipc::lsp_format>(result.list.data, list);
        assert(decoded && "the worker encodes the list");
        co_return to_raw(feature::finish_completion(std::move(list),
                                                    *result.include,
                                                    compile.candidates,
                                                    project.query(),
                                                    project.project.dep_graph,
                                                    path_id,
                                                    project.search_of(path_id),
                                                    settings.include_delimiters,
                                                    at_most(settings.code_completion.limit)));
    });

    // Signature help, asked of a stateless worker. Pauses background
    // indexing for the request's span.
    on_document<protocol::SignatureHelpParams>(
        [this](RequestContext& ctx, const auto& params, ResolvedDoc document) -> RawResult {
            auto& [path, path_id, served, version, ticket] = document;
            auto& session = ticket.session;
            auto& project = *served;
            if(!ticket.fresh()) {
                co_await async::fail(content_modified());
            }
            if(auto offset = session->positions().offset(params.position, server.position_encoding);
               offset &&
               !feature::can_hold_call(session->text(), *offset, project.dialect(path_id))) {
                co_return codec::raw_value{"null"};
            }
            project.start_compiling(path_id);
            auto pause = ScopedPause(project.project.background_index);
            // The popup the client shows: the user may have moved it to another
            // overload.
            std::string selected;
            if(params.context && params.context->active_signature_help) {
                auto& shown = *params.context->active_signature_help;
                auto active = shown.active_signature.value_or(0);
                if(active < shown.signatures.size()) {
                    selected = shown.signatures[active].label;
                }
            }
            co_return co_await project.stateless_request(
                ticket,
                feature::RequestKind::SignatureHelp,
                session->positions().offset_clamped(params.position, server.position_encoding),
                worker::SignatureHelpParams{.selected = selected},
                ctx.cancellation);
        });

    on_document<protocol::DocumentFormattingParams>(
        [this](RequestContext& ctx, const auto& params, ResolvedDoc document) {
            return format_document(std::move(document.project),
                                   std::move(document.ticket),
                                   std::nullopt,
                                   ctx.cancellation,
                                   server.position_encoding);
        });
    on_document<protocol::DocumentRangeFormattingParams>(
        [this](RequestContext& ctx, const auto& params, ResolvedDoc document) {
            return format_document(std::move(document.project),
                                   std::move(document.ticket),
                                   params.range,
                                   ctx.cancellation,
                                   server.position_encoding);
        });

    // Code actions on a range of the buffer: the worker computes them
    // against its AST, and their index requests are resolved against the
    // open documents as their projects serve them (feature::resolve_actions).
    // The edits name the document the request came from, a second name
    // sharing the first name's buffer included.
    on_document<protocol::CodeActionParams>([this](RequestContext& ctx,
                                                   const auto& params,
                                                   ResolvedDoc document) -> RawResult {
        auto& [path, path_id, served, version, ticket] = document;
        auto& session = ticket.session;
        auto& project = *served;
        auto encoding = server.position_encoding;
        auto& files = project.project.file_table;
        // The client's kind filter (LSP CodeActionContext.only); empty keeps
        // all.
        auto only = params.context.only.value_or(std::vector<protocol::CodeActionKind>());
        // Only a user asking for actions gets the switches, which look the
        // listings up: an editor asks on every move of the cursor.
        bool offer_switches =
            params.context.trigger_kind != protocol::CodeActionTriggerKind::Automatic;

        // Code actions are AST products the index cannot compute; a document
        // that is not compiled answers honestly empty rather than forcing a
        // compile.
        auto route = co_await pick_route(document, {.needs_ast = true});
        if(route == Route::Outdated) {
            co_await async::fail(content_modified());
        }
        std::vector<protocol::CodeAction> result;
        if(feature::admits_any(only) && route == Route::AST) {
            // Clamped against the buffer the ticket was taken on: a buffer
            // that moves before the reply arrives turns the reply into
            // ContentModified.
            auto actions =
                co_await project
                    .ast_request(
                        ticket,
                        feature::RequestKind::CodeAction,
                        worker::CodeActionParams{
                            .range = session->positions().offset_range(params.range, encoding),
                            .only = only,
                        },
                        ctx.cancellation)
                    .or_fail();

            ActionResolver resolver(server, project, path_id);
            result =
                resolver.to_protocol(std::move(actions), only, *session, path, version, encoding);
            if(!disabled_actions) {
                std::erase_if(result, [](const protocol::CodeAction& action) {
                    return action.disabled.has_value();
                });
            }
            if(!versioned_edits) {
                for(auto& action: result) {
                    if(action.edit) {
                        unversion(*action.edit);
                    }
                }
            }
        }
        // Listed after the compile the actions waited for: a header's first
        // one decides whether it is self-contained, which changes its listing
        // and outdates the epoch before.
        if(!offer_switches || !project.find_document(path_id)) {
            co_return to_raw(result);
        }
        auto uri = feature::to_uri(files.display(path_id));
        if(feature::admits(only, context_action_kind)) {
            auto current = co_await server.current_context(path_id);
            auto listing = server.query_contexts(path_id, {.uri = uri});
            result.append_range(context_actions(uri, current, listing));
        }
        if(feature::admits(only, configuration_action_kind)) {
            result.append_range(configuration_actions(uri, list_configurations(project.project)));
        }
        co_return to_raw(result);
    });

    // Rename from the project's index (see feature/rename.cppm), never a
    // recompile. prepareRename answers the name token at the position, or an
    // error saying why the symbol there cannot be renamed.
    on_document<protocol::PrepareRenameParams>(
        [this](RequestContext& ctx, const auto& params, ResolvedDoc document) -> RawResult {
            auto& project = *document.project;
            co_return co_await navigate(project,
                                        document.ticket,
                                        document.path_id,
                                        params.position,
                                        "null",
                                        [&](const index::IndexQuery::Cursor& cursor) {
                                            return prepare_rename(server,
                                                                  project,
                                                                  document.path_id,
                                                                  cursor,
                                                                  server.position_encoding);
                                        });
        },
        {.closed = true});

    // Null when nothing at the position can be renamed or the file fails to
    // compile; an error names the conflicts, or the files whose index is not
    // current, that keep the rename from being made. The open documents are
    // read as the editor holds them, and as the projects they belong to
    // index them.
    on_document<protocol::RenameParams>(
        [this](RequestContext& ctx, const auto& params, ResolvedDoc document) -> RawResult {
            auto& [path, path_id, served, version, ticket] = document;
            auto& session = ticket.session;
            auto& project = served->project;
            auto& position = params.position;
            auto& new_name = params.new_name;
            if(session) {
                if(auto stop = co_await served->navigation_gate(ticket)) {
                    co_return co_await stop_reply(std::move(*stop));
                }
            }
            auto cursor = served->cursor_at(path_id, position);
            if(!cursor) {
                co_return codec::raw_value{"null"};
            }
            auto query = served->editing_query();
            auto at = feature::rename_at(query, *cursor);
            if(!at) {
                co_await async::fail(request_failed(std::move(at.error())));
            }

            // An open unit's own compile indexes its buffer.
            auto pending =
                project.units_pending([&](Fid unit) { return query.serving(unit).has_value(); });
            auto plan =
                with_rename_scope(server, *served, path_id, [&](feature::RenameScope scope) {
                    scope.units_pending = pending;
                    return feature::plan_rename(query,
                                                project.file_table,
                                                at->target,
                                                new_name,
                                                scope);
                });
            if(plan.blocked()) {
                co_await async::fail(request_failed(feature::refusal(plan)));
            }
            auto renamed = feature::to_protocol(
                plan,
                new_name,
                [&](Fid file) -> std::optional<int> {
                    auto open = server.find_session(file);
                    return open ? std::optional(open->version) : std::nullopt;
                },
                server.position_encoding);
            auto& [edit, notice] = renamed;
            if(!versioned_edits) {
                unversion(edit);
            }
            if(!notice.empty()) {
                peer.send_notification(protocol::ShowMessageParams{
                    .type = protocol::MessageType::Warning,
                    .message = std::move(notice),
                });
            }
            co_return to_raw(edit);
        },
        {.closed = true});
}

}  // namespace clice
