module clice;

import :feature.code_actions;
import :feature.code_actions.action;
import :feature.code_actions.change_signature;
import :feature.formatting;
import :feature.protocol;
import :index.query;
import :index.query.locate;
import :index.query.reach;
import :index.shard;
import :index.query.site;
import :index.symbol;
import :index.search.locator;
import :semantic.symbol;
import :syntax.lexer;
import :syntax.lexical_scan;
import :syntax.source_text;
import :vfs.file_system;
import :vfs.file_table;
import :vfs.path;

namespace clice::feature {

namespace {

/// The texts of the definitions no other source defines yet: this TU
/// proved nothing defines them here, another TU may.
std::vector<std::string> kept_definitions(llvm::ArrayRef<DefinitionPiece> pieces,
                                          const index::IndexQuery* query,
                                          Fid file) {
    std::vector<std::string> kept;
    for(const auto& piece: pieces) {
        if(!query || !query->first_site(piece.entity, file, RelationKind::Definition)) {
            kept.push_back(piece.text);
        }
    }
    return kept;
}

/// The end of the last definition of a member of `container` in the
/// host's serving index, in the coordinates that source guarantees: the
/// relations are read directly, as an open host's own index knows its
/// definitions before the background index merges them into the project
/// index.
std::optional<index::LineColumn> after_members(const index::IndexQuery& query,
                                               Fid host,
                                               std::uint64_t container) {
    auto source = query.serving(host);
    if(!source) {
        return std::nullopt;
    }
    std::optional<index::LineColumn> after;
    source->shard->for_each_relation([&](index::SymbolHash hash, const index::Relation& relation) {
        if(relation.kind != RelationKind::Definition) {
            return true;
        }
        auto chain = query.container_chain(hash, source->file);
        if(ranges::none_of(chain,
                           [&](const index::SymbolInfo& each) { return each.hash == container; })) {
            return true;
        }
        auto extent = index::extent_of(*source, relation);
        if(!extent) {
            return true;
        }
        auto end = extent->end;
        if(!after || std::pair(end.line, end.column) > std::pair(after->line, after->column)) {
            after = end;
        }
        return true;
    });
    return after;
}

/// The actions an UnresolvedNameRequest resolves to, but the lines `seen`
/// holds already: for each symbol spelling the name exactly in its scope,
/// the import of the module reaching it where the file takes one, else the
/// include of each header declaring it (index::declaring_headers).
void reach_name(const UnresolvedNameRequest& request,
                const protocol::CodeActionKind& kind,
                const ResolveInputs& inputs,
                llvm::StringSet<>& seen,
                std::vector<ResolvedAction>& resolved) {
    auto imported = [&](const index::ModuleReach& reach) {
        auto line = request.importer ? action::import_line(reach, *request.importer) : std::nullopt;
        if(line && seen.insert(*line).second) {
            auto offset = request.import_offset;
            resolved.push_back({
                .title = std::format("Add {}", llvm::StringRef(*line).rtrim('\n')),
                .kind = kind,
                .edits = {{{offset, offset}, *line}},
            });
        }
        return line.has_value();
    };
    auto include = [&](llvm::StringRef argument) {
        if(seen.insert(argument).second) {
            auto offset = request.insertion.offset;
            resolved.push_back({
                .title = std::format("Add #include {}", argument),
                .kind = kind,
                .edits = {{{offset, offset}, request.insertion.text(argument)}},
            });
        }
    };
    // The symbols spelling the name exactly in its scope, with the module
    // reaching each.
    std::vector<std::pair<index::SymbolHash, index::ModuleReach>> named;
    if(inputs.query) {
        index::Locator symbol_query;
        symbol_query.mode = index::Locator::Mode::Exact;
        symbol_query.pattern = request.name;
        for(auto segment: llvm::split(llvm::StringRef(request.scope), "::")) {
            if(!segment.empty()) {
                symbol_query.scope.push_back({.name = segment.str()});
            }
        }
        for(const auto& located: index::locate(*inputs.query, symbol_query)) {
            if(located.symbol.name != request.name) {
                continue;
            }
            auto reach = inputs.graph ? index::module_reach(*inputs.query,
                                                            *inputs.graph,
                                                            inputs.file,
                                                            located.symbol,
                                                            located.site.file)
                                      : index::ModuleReach{};
            named.emplace_back(located.symbol.hash, std::move(reach));
        }
    }
    // A name of the standard library takes the header its table names, a
    // module re-exporting it as any other name, else the project's `std`.
    if(request.standard_header) {
        auto reach = inputs.graph ? index::standard_reach(*inputs.graph) : index::ModuleReach{};
        auto exported =
            ranges::find_if(named, [](const auto& each) { return !each.second.module.empty(); });
        if(!imported(exported != named.end() ? exported->second : reach)) {
            include(*request.standard_header);
        }
        return;
    }
    for(const auto& [symbol, reach]: named) {
        if(imported(reach) || reach.module_only) {
            continue;
        }
        for(auto header: index::declaring_headers(*inputs.query, symbol, inputs.file)) {
            if(auto argument = inputs.include_argument(header)) {
                include(*argument);
            }
        }
    }
}

/// Where a UsesRequest's symbols are named outside the focus file, but
/// inside their own definitions, by file and offset.
std::vector<index::Site> uses_elsewhere(const index::IndexQuery& query,
                                        const UsesRequest& request,
                                        Fid file) {
    std::vector<index::Site> own;
    for(auto symbol: request.symbols) {
        for(auto& placed: query.definitions(symbol, file)) {
            own.push_back(std::move(placed.extent));
        }
    }
    auto inside_own = [&](const index::Site& site) {
        return ranges::any_of(own, [&](const index::Site& extent) {
            return extent.file == site.file && extent.range.begin <= site.range.begin &&
                   site.range.end <= extent.range.end;
        });
    };
    std::vector<index::Site> uses;
    for(auto symbol: request.symbols) {
        for(auto kind: {RelationKind::Reference, RelationKind::Candidate, RelationKind::Guess}) {
            for(auto& site: query.sites(symbol, file, kind)) {
                if(site.file != file && !inside_own(site)) {
                    uses.push_back(std::move(site));
                }
            }
        }
    }
    index::dedup_sites(uses);
    ranges::sort(uses, {}, [](const index::Site& site) { return index::site_key(site); });
    return uses;
}

/// Why the index may not know every use of a UsesRequest's symbols: a unit
/// of the build it holds no record of, or a file other than the focus file
/// that moved on since it was indexed and spells one of their names.
std::optional<std::string> unknown_uses(const index::IndexQuery& query,
                                        const UsesRequest& request,
                                        const ResolveInputs& inputs) {
    if(inputs.units_pending) {
        return std::format("the index does not hold every file of the build yet, which may use {}",
                           request.subject);
    }
    llvm::SmallVector<std::string, 2> names;
    for(auto symbol: request.symbols) {
        if(auto info = query.symbol_info(symbol, inputs.file)) {
            names.push_back(info->name);
        }
    }
    auto spells = [&](llvm::StringRef text, llvm::StringRef name) {
        for(auto at = text.find(name); at != llvm::StringRef::npos; at = text.find(name, at + 1)) {
            auto end = at + name.size();
            if((at == 0 || !clang::isAsciiIdentifierContinue(text[at - 1])) &&
               (end == text.size() || !clang::isAsciiIdentifierContinue(text[end]))) {
                return true;
            }
        }
        return false;
    };
    for(auto file: query.outdated_files()) {
        auto* text = file == inputs.file ? nullptr : inputs.text_of(file);
        if(text && ranges::any_of(names, [&](llvm::StringRef name) {
               return spells(text->text(), name);
           })) {
            return std::format("{} changed since it was indexed", query.file_table().display(file));
        }
    }
    return std::nullopt;
}

/// The removal of the declarations and definitions of a UsesRequest's
/// symbols in the files other than the focus file, each with the lines it
/// owns, with the comments above it; the error says why one cannot be
/// removed.
std::expected<std::vector<FileEdits>, std::string>
    removals_elsewhere(const index::IndexQuery& query, const UsesRequest& request, Fid file) {
    std::vector<FileEdits> removals;
    llvm::DenseSet<std::pair<Fid, std::uint32_t>> seen;
    std::optional<std::string> error;
    const auto& dialect = raw_dialect(clang::Language::CXX, clang::LangStandard::lang_cxx26);
    auto remove = [&](const index::IndexSource& source, const index::Relation& relation) {
        if(source.file == file) {
            return true;
        }
        auto extent = index::extent_of(source, relation);
        if(!extent) {
            error = std::format("the declaration of {} in {} cannot be removed alone",
                                request.subject,
                                path::filename(source.path));
            return false;
        }
        if(!seen.insert({source.file, extent->range.begin}).second) {
            return true;
        }
        std::string kept;
        auto text = query.source_text(source, kept);
        if(!text) {
            error = std::format("{} cannot be read", path::filename(source.path));
            return false;
        }
        SourceText scanned(*text, dialect);
        auto removed = action::declaration_removal(*text,
                                                   scanned.lexical(),
                                                   scanned.comments(),
                                                   extent->range);
        if(!removed) {
            error = std::format("the declaration of {} in {} cannot be removed alone",
                                request.subject,
                                path::filename(source.path));
            return false;
        }
        auto path = query.file_table().resolve(source.file).str();
        auto entry = ranges::find(removals, path, &FileEdits::path);
        if(entry == removals.end()) {
            entry = removals.insert(removals.end(),
                                    FileEdits{.path = path, .hash = vfs::content_hash(*text)});
        }
        entry->edits.push_back({*removed, ""});
        return true;
    };
    for(auto symbol: request.symbols) {
        for(auto kind: {RelationKind::Declaration, RelationKind::Definition}) {
            query.for_each_relation(symbol,
                                    file,
                                    kind,
                                    index::IndexQuery::Order::LiveFirst,
                                    {},
                                    remove);
            if(error) {
                return std::unexpected(std::move(*error));
            }
        }
    }
    for(auto& entry: removals) {
        ranges::sort(entry.edits, {}, [](const TextReplacement& edit) { return edit.range.begin; });
    }
    return removals;
}

/// A UsesRequest's action, disabled where another file uses its symbols or
/// the index may not know all that does; with its removals elsewhere.
ResolvedAction resolve_uses(CodeAction action,
                            const UsesRequest& request,
                            const ResolveInputs& inputs) {
    ResolvedAction resolved{
        .title = std::move(action.title),
        .kind = std::move(action.kind),
        .edits = std::move(action.edits),
        .files = std::move(action.files),
        .disabled = std::move(action.disabled),
    };
    if(!inputs.query) {
        return resolved;
    }
    auto disable = [&](std::string reason) {
        resolved.edits.clear();
        resolved.files.clear();
        resolved.disabled = std::move(reason);
    };
    // The index says where better than the compile did.
    if(auto uses = uses_elsewhere(*inputs.query, request, inputs.file); !uses.empty()) {
        llvm::SmallVector<std::string, 3> places;
        for(auto& site: llvm::ArrayRef(uses).take_front(3)) {
            places.push_back(std::format("{}:{}", path::filename(site.path), site.begin.line + 1));
        }
        disable(std::format("{} is used at {}{}",
                            request.subject,
                            llvm::join(places, ", "),
                            uses.size() > 3 ? " and more" : ""));
        return resolved;
    }
    if(resolved.disabled) {
        return resolved;
    }
    if(auto reason = unknown_uses(*inputs.query, request, inputs)) {
        disable(std::move(*reason));
        return resolved;
    }
    if(request.remove) {
        auto removals = removals_elsewhere(*inputs.query, request, inputs.file);
        if(!removals) {
            disable(std::move(removals.error()));
            return resolved;
        }
        resolved.files.append_range(std::move(*removals));
    }
    return resolved;
}

/// Edits of documents as an LSP code action.
protocol::CodeAction to_protocol(std::string title,
                                 protocol::CodeActionKind kind,
                                 std::vector<protocol::TextDocumentEdit> changes) {
    protocol::WorkspaceEdit edit;
    edit.document_changes = std::vector<protocol::variant<protocol::TextDocumentEdit,
                                                          protocol::CreateFile,
                                                          protocol::RenameFile,
                                                          protocol::DeleteFile>>{};
    for(auto& change: changes) {
        edit.document_changes->emplace_back(std::move(change));
    }
    return protocol::CodeAction{
        .title = std::move(title),
        .kind = std::move(kind),
        .edit = std::move(edit),
    };
}

}  // namespace

bool admits(llvm::ArrayRef<protocol::CodeActionKind> only, llvm::StringRef kind) {
    if(only.empty()) {
        return true;
    }
    return ranges::any_of(only, [&](const protocol::CodeActionKind& wanted) {
        llvm::StringRef prefix = wanted;
        return kind == prefix || (kind.starts_with(prefix) && kind[prefix.size()] == '.');
    });
}

bool admits_any(llvm::ArrayRef<protocol::CodeActionKind> only) {
    return ranges::any_of(code_action_kinds,
                          [&](llvm::StringRef kind) { return admits(only, kind); });
}

auto resolve_actions(std::vector<CodeAction> actions,
                     llvm::ArrayRef<protocol::CodeActionKind> only,
                     const ResolveInputs& inputs) -> std::vector<ResolvedAction> {
    std::vector<ResolvedAction> resolved;
    // The standard library's table and the index may name one header.
    llvm::StringSet<> reached;
    for(auto& action: actions) {
        if(!admits(only, action.kind)) {
            continue;
        }
        if(!action.index) {
            resolved.push_back({
                .title = std::move(action.title),
                .kind = std::move(action.kind),
                .edits = std::move(action.edits),
                .files = std::move(action.files),
                .disabled = std::move(action.disabled),
            });
            continue;
        }
        if(auto* request = std::get_if<UsesRequest>(&*action.index)) {
            auto uses = std::move(*request);
            resolved.push_back(resolve_uses(std::move(action), uses, inputs));
            continue;
        }
        if(auto* request = std::get_if<DefineRequest>(&*action.index)) {
            auto kept = kept_definitions(request->pieces, inputs.query, inputs.file);
            if(kept.empty()) {
                continue;
            }
            auto text = request->before + llvm::join(kept, "\n") + request->after;
            resolved.push_back({
                .title = std::move(action.title),
                .kind = std::move(action.kind),
                .edits = format_edits(inputs.path, inputs.content, {{request->range, text}}
                    ),
            });
        } else if(auto* request = std::get_if<DefineInHostRequest>(&*action.index)) {
            auto kept = kept_definitions(request->pieces, inputs.query, inputs.file);
            if(kept.empty()) {
                continue;
            }
            if(!inputs.host.valid()) {
                resolved.push_back({
                    .title = std::move(action.title),
                    .kind = std::move(action.kind),
                    .host_definitions = std::move(kept),
                });
                continue;
            }
            auto text = format_snippet(inputs.host_style_path, llvm::join(kept, "\n"));
            std::optional<HostInsertion> insertion;
            if(auto after = inputs.query && request->container != 0
                                ? after_members(*inputs.query, inputs.host, request->container)
                                : std::nullopt) {
                // The definition it follows ends in its own line break.
                insertion = HostInsertion{
                    .at = *after,
                    .text = "\n\n" + llvm::StringRef(text).rtrim('\n').str(),
                };
            } else if(auto* host_text = inputs.host_text()) {
                auto content = host_text->text();
                insertion = HostInsertion{
                    .at = *index::line_column(host_text->positions(),
                                              static_cast<std::uint32_t>(content.size())),
                    .text = (content.empty() || content.ends_with('\n') ? "\n" : "\n\n") + text,
                };
            } else {
                continue;
            }
            resolved.push_back({
                .title = std::format("{} in {}", action.title, path::filename(inputs.host_path)),
                .kind = std::move(action.kind),
                .host = std::move(insertion),
            });
        } else if(auto* request = std::get_if<SignatureRequest>(&*action.index)) {
            if(!inputs.before_edit) {
                continue;
            }
            auto change = plan_signature_change(*request,
                                                {
                                                    .query = *inputs.before_edit,
                                                    .files = *inputs.files,
                                                    .file = inputs.file,
                                                    .path = inputs.path,
                                                    .content = inputs.content,
                                                    .scope = *inputs.scope,
                                                    .units_pending = inputs.units_pending,
                                                });
            if(!change) {
                continue;
            }
            resolved.push_back({
                .title = std::move(action.title),
                .kind = std::move(action.kind),
                .edits = std::move(change->focus),
                .files = std::move(change->others),
                .disabled = change->refusal.empty() ? std::nullopt
                                                    : std::optional(std::move(change->refusal)),
                .notice = std::move(change->notice),
            });
        } else {
            reach_name(std::get<UnresolvedNameRequest>(*action.index),
                       action.kind,
                       inputs,
                       reached,
                       resolved);
        }
    }
    return resolved;
}

auto to_protocol(std::vector<ResolvedAction> actions,
                 const PositionMap& positions,
                 PositionEncoding encoding,
                 const protocol::OptionalVersionedTextDocumentIdentifier& focus,
                 const protocol::OptionalVersionedTextDocumentIdentifier& host,
                 llvm::function_ref<std::optional<EditedFile>(llvm::StringRef path)> edited)
    -> std::vector<protocol::CodeAction> {
    std::vector<protocol::CodeAction> result;
    for(auto& action: actions) {
        if(action.disabled) {
            result.push_back(protocol::CodeAction{
                .title = std::move(action.title),
                .kind = std::move(action.kind),
                .disabled = protocol::CodeActionDisabled{.reason = std::move(*action.disabled)},
            });
            continue;
        }
        if(!action.host_definitions.empty()) {
            continue;
        }
        std::vector<protocol::TextDocumentEdit> changes;
        auto add = [&](const protocol::OptionalVersionedTextDocumentIdentifier& document,
                       std::vector<protocol::TextEdit> edits) {
            auto& change =
                changes.emplace_back(protocol::TextDocumentEdit{.text_document = document});
            for(auto& edit: edits) {
                change.edits.emplace_back(std::move(edit));
            }
        };
        if(action.host) {
            auto at = action.host->at.position(encoding);
            add(host,
                {
                    protocol::TextEdit{.range = {at, at},
                                       .new_text = std::move(action.host->text)}
            });
        }
        if(!action.edits.empty()) {
            auto edits = to_protocol(action.edits, positions, encoding);
            if(!edits) {
                continue;
            }
            add(focus, std::move(*edits));
        }
        bool applies = true;
        for(auto& file: action.files) {
            auto found = edited(file.path);
            auto edits = found && vfs::content_hash(found->text->text()) == file.hash
                             ? to_protocol(file.edits, found->text->positions(), encoding)
                             : std::nullopt;
            if(!edits) {
                applies = false;
                break;
            }
            add(found->document, std::move(*edits));
        }
        if(!applies || changes.empty()) {
            continue;
        }
        auto converted =
            to_protocol(std::move(action.title), std::move(action.kind), std::move(changes));
        if(!action.notice.empty()) {
            auto argument = codec::dyn::to_dyn<ipc::lsp_format>(protocol::ShowMessageParams{
                .type = protocol::MessageType::Warning,
                .message = std::move(action.notice),
            });
            assert(argument && "a message encodes");
            converted.command = protocol::Command{
                .title = "Show what the action left alone",
                .command = std::string(show_notice_command),
                .arguments = std::vector{std::move(*argument)},
            };
        }
        result.push_back(std::move(converted));
    }
    return result;
}

}  // namespace clice::feature
