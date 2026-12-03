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
import :syntax.source_text;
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

using DocumentChange = protocol::variant<protocol::TextDocumentEdit,
                                         protocol::CreateFile,
                                         protocol::RenameFile,
                                         protocol::DeleteFile>;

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
            });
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
                .elsewhere = std::move(change->others),
                .refusal = std::move(change->refusal),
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

auto to_protocol(std::vector<ResolvedAction> actions, const ActionForm& form)
    -> std::vector<protocol::CodeAction> {
    std::vector<protocol::CodeAction> result;
    for(auto& action: actions) {
        if(!action.refusal.empty()) {
            if(form.disabled) {
                result.push_back({
                    .title = std::move(action.title),
                    .kind = std::move(action.kind),
                    .disabled = protocol::CodeActionDisabled{.reason = std::move(action.refusal)},
                });
            }
            continue;
        }
        if(!action.host_definitions.empty()) {
            continue;
        }
        std::vector<DocumentChange> changes;
        if(action.host) {
            auto at = action.host->at.position(form.encoding);
            changes.emplace_back(protocol::TextDocumentEdit{
                .text_document = form.host,
                .edits = {protocol::TextEdit{
                    .range = {at, at},
                    .new_text = std::move(action.host->text),
                }},
            });
        }
        if(!action.edits.empty()) {
            auto edits = to_protocol(action.edits, form.positions, form.encoding);
            if(!edits) {
                continue;
            }
            protocol::TextDocumentEdit change{.text_document = form.focus};
            for(auto& edit: *edits) {
                change.edits.emplace_back(std::move(edit));
            }
            changes.emplace_back(std::move(change));
        }
        protocol::TextDocumentEdit* other = nullptr;
        for(auto& edit: action.elsewhere) {
            auto uri = to_uri(edit.site.path);
            if(!other || other->text_document.uri != uri) {
                other = &std::get<protocol::TextDocumentEdit>(
                    changes.emplace_back(protocol::TextDocumentEdit{
                        .text_document = {.uri = uri, .version = form.version_of(edit.site.file)},
                }));
            }
            other->edits.emplace_back(protocol::TextEdit{
                .range = to_range(edit.site, form.encoding),
                .new_text = std::move(edit.text),
            });
        }
        protocol::CodeAction converted{
            .title = std::move(action.title),
            .kind = std::move(action.kind),
            .edit = protocol::WorkspaceEdit{.document_changes = std::move(changes)},
        };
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
