module clice;

import :feature.code_actions;
import :feature.code_actions.action;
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
    std::vector<std::pair<index::IndexQuery::Located, index::ModuleReach>> named;
    if(inputs.query) {
        index::Locator symbol_query;
        symbol_query.mode = index::Locator::Mode::Exact;
        symbol_query.pattern = request.name;
        for(auto segment: llvm::split(llvm::StringRef(request.scope), "::")) {
            if(!segment.empty()) {
                symbol_query.scope.push_back({.name = segment.str()});
            }
        }
        for(auto& located: index::locate(*inputs.query, symbol_query)) {
            if(located.symbol.name != request.name) {
                continue;
            }
            auto reach = inputs.graph ? index::module_reach(*inputs.query,
                                                            *inputs.graph,
                                                            inputs.file,
                                                            located.symbol,
                                                            located.site.file)
                                      : index::ModuleReach{};
            named.emplace_back(std::move(located), std::move(reach));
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
    for(const auto& [located, reach]: named) {
        if(imported(reach) || reach.module_only) {
            continue;
        }
        for(auto header:
            index::declaring_headers(*inputs.query, located.symbol.hash, inputs.file)) {
            if(auto argument = inputs.include_argument(header)) {
                include(*argument);
            }
        }
    }
}

/// One file's edits as an LSP code action.
protocol::CodeAction to_protocol(std::string title,
                                 protocol::CodeActionKind kind,
                                 protocol::TextDocumentEdit change) {
    protocol::WorkspaceEdit edit;
    edit.document_changes = std::vector<protocol::variant<protocol::TextDocumentEdit,
                                                          protocol::CreateFile,
                                                          protocol::RenameFile,
                                                          protocol::DeleteFile>>{};
    edit.document_changes->emplace_back(std::move(change));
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
                 const protocol::OptionalVersionedTextDocumentIdentifier& host)
    -> std::vector<protocol::CodeAction> {
    std::vector<protocol::CodeAction> result;
    for(auto& action: actions) {
        protocol::TextDocumentEdit change;
        if(action.host) {
            auto at = action.host->at.position(encoding);
            change.text_document = host;
            change.edits.emplace_back(protocol::TextEdit{
                .range = {at, at},
                .new_text = std::move(action.host->text)
            });
        } else if(action.host_definitions.empty()) {
            auto edits = to_protocol(action.edits, positions, encoding);
            if(!edits) {
                continue;
            }
            change.text_document = focus;
            for(auto& edit: *edits) {
                change.edits.emplace_back(std::move(edit));
            }
        } else {
            continue;
        }
        result.push_back(
            to_protocol(std::move(action.title), std::move(action.kind), std::move(change)));
    }
    return result;
}

}  // namespace clice::feature
