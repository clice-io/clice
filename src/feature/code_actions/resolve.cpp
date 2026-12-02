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
import :support.text;
import :syntax.lexical_scan;
import :index.search.locator;
import :semantic.symbol;
import :syntax.source_text;
import :vfs.file_table;
import :vfs.path;

namespace clice::feature {

namespace {

/// The pieces no other source defines yet: this TU proved nothing defines
/// them here, another TU may. A piece without an entity is kept.
std::vector<DefinitionPiece> kept_pieces(std::vector<DefinitionPiece> pieces,
                                         const index::IndexQuery* query,
                                         Fid file) {
    std::erase_if(pieces, [&](const DefinitionPiece& piece) {
        return piece.entity != 0 && query &&
               query->first_site(piece.entity, file, RelationKind::Definition);
    });
    return pieces;
}

/// The pieces' texts joined by blank lines: their scoped texts, each
/// prefixed by `prefix`, or their file scope ones.
std::string joined(llvm::ArrayRef<DefinitionPiece> pieces,
                   bool scoped,
                   llvm::StringRef prefix = {}) {
    std::string text;
    for(const auto& piece: pieces) {
        if(!text.empty()) {
            text += '\n';
        }
        text += prefix;
        text += scoped ? piece.scoped : piece.text;
    }
    return text;
}

/// The ends of the function definitions of the members of `container` in
/// the serving index of `file`, in order, in the coordinates that source
/// guarantees: the relations are read directly, as an open file's own
/// index knows its definitions before the background index merges them
/// into the project index. A class's or a variable's definition ends
/// before its `;`, and a definition in the body of a class or a function
/// there ends where text at file scope cannot go.
std::vector<index::LineColumn> member_ends(const index::IndexQuery& query,
                                           Fid file,
                                           std::uint64_t container) {
    auto source = query.serving(file);
    if(!source) {
        return {};
    }
    std::vector<LocalSourceRange> bodies;
    std::vector<index::Site> members;
    source->shard->for_each_relation([&](index::SymbolHash hash, const index::Relation& relation) {
        if(relation.kind != RelationKind::Definition) {
            return true;
        }
        auto symbol = query.symbol_info(hash, source->file);
        auto extent = symbol ? index::extent_of(*source, relation) : std::nullopt;
        if(!extent) {
            return true;
        }
        if(index::is_function(symbol->kind)) {
            bodies.push_back(extent->range);
            auto chain = query.container_chain(hash, source->file);
            if(ranges::any_of(chain, [&](const index::SymbolInfo& each) {
                   return each.hash == container;
               })) {
                members.push_back(std::move(*extent));
            }
        } else if(symbol->kind == SymbolKind::Class || symbol->kind == SymbolKind::Struct ||
                  symbol->kind == SymbolKind::Union) {
            bodies.push_back(extent->range);
        }
        return true;
    });
    std::erase_if(members, [&](const index::Site& member) {
        return ranges::any_of(bodies, [&](LocalSourceRange body) {
            return body.begin <= member.range.begin && member.range.end <= body.end &&
                   (body.begin != member.range.begin || body.end != member.range.end);
        });
    });
    ranges::sort(members, {}, [](const index::Site& member) { return member.range.begin; });
    return ranges::to<std::vector>(members | views::transform(&index::Site::end));
}

/// Whether `target`'s compile reads each file of `reads`: includes a
/// header, is or imports a module unit.
bool reads_all(const ResolveInputs& inputs, Fid target, llvm::ArrayRef<std::string> reads) {
    if(reads.empty()) {
        return true;
    }
    if(!inputs.graph) {
        return false;
    }
    auto& files = inputs.query->file_table();
    auto closure = inputs.graph->include_closure(target);
    return ranges::all_of(reads, [&](const std::string& path) {
        auto file = files.intern(Spelling::absolute(path));
        if(inputs.graph->module_of(file).empty()) {
            return closure.contains(file);
        }
        bool imports = file == target;
        inputs.query->project().for_each_importer(file, [&](Fid importer) {
            imports |= importer == target;
        });
        return imports;
    });
}

/// Whether `target`'s index declares at namespace scope another entity of
/// a name `names` holds than those the text's compile saw: lookup there
/// may find it.
// LIMITATION: a file the index holds nothing of declares nothing here, and
// a name a using-directive of the file brings in goes unseen: a body moved
// there may find another entity than it did.
bool declares_other(const ResolveInputs& inputs, Fid target, llvm::ArrayRef<UsedName> names) {
    if(names.empty()) {
        return false;
    }
    auto source = inputs.query->serving(target);
    if(!source) {
        return false;
    }
    bool declares = false;
    source->shard->for_each_relation([&](index::SymbolHash hash, const index::Relation& relation) {
        if(!RelationKind(relation.kind).declares()) {
            return true;
        }
        auto symbol = inputs.query->symbol_info(hash, source->file);
        auto used = symbol ? ranges::find(names, llvm::StringRef(symbol->name), &UsedName::name)
                           : names.end();
        declares = used != names.end() && !ranges::contains(used->entities, hash) &&
                   ranges::all_of(inputs.query->container_chain(hash, source->file),
                                  [](const index::SymbolInfo& each) {
                                      return each.kind == SymbolKind::Namespace;
                                  });
        return !declares;
    });
    return declares;
}

/// Whether `target`'s index defines each of `entities`.
bool defines_all(const ResolveInputs& inputs, Fid target, llvm::ArrayRef<std::uint64_t> entities) {
    if(entities.empty()) {
        return true;
    }
    auto source = inputs.query->serving(target);
    if(!source) {
        return false;
    }
    llvm::SmallDenseSet<std::uint64_t, 4> defined;
    source->shard->for_each_relation([&](index::SymbolHash hash, const index::Relation& relation) {
        if(relation.kind == RelationKind::Definition && ranges::contains(entities, hash)) {
            defined.insert(hash);
        }
        return true;
    });
    return defined.size() == entities.size();
}

/// Where the last definition of one of `entities` in `target`'s serving
/// index ends.
std::optional<index::LineColumn> last_definition(const ResolveInputs& inputs,
                                                 Fid target,
                                                 llvm::ArrayRef<std::uint64_t> entities) {
    auto source = entities.empty() ? std::nullopt : inputs.query->serving(target);
    if(!source) {
        return std::nullopt;
    }
    std::optional<index::LineColumn> last;
    source->shard->for_each_relation([&](index::SymbolHash hash, const index::Relation& relation) {
        if(relation.kind != RelationKind::Definition || !ranges::contains(entities, hash)) {
            return true;
        }
        if(auto extent = index::extent_of(*source, relation);
           extent && (!last || std::pair(extent->end.line, extent->end.column) >
                                   std::pair(last->line, last->column))) {
            last = extent->end;
        }
        return true;
    });
    return last;
}

/// Where an InsertionRequest's pieces go in `target`, shown and formatted
/// as `other` says: after the last definition of a member of its
/// container with a body, at file scope or in a block of its namespace,
/// past what the text uses there, else
/// at the end of the last block of its namespace past the file's includes,
/// in a module's purview, else at the end of the file or, for a
/// declaration, of the purview.
std::optional<PlacedEdit> placement_in(const InsertionRequest& request,
                                       llvm::ArrayRef<DefinitionPiece> pieces,
                                       Fid target,
                                       llvm::StringRef path,
                                       const OtherFile& other,
                                       const ResolveInputs& inputs) {
    auto format = [&](std::string text) {
        return format_snippet(other.style_path, text);
    };
    auto* read = inputs.text(path);
    if(!read) {
        return std::nullopt;
    }
    auto& text = *read;
    auto content = text.text();
    const auto& lexical = text.lexical();
    auto positions = text.positions();
    auto at = [&](std::uint32_t offset) {
        return *index::line_column(positions, offset);
    };
    auto blocks = action::namespace_blocks(content, lexical);
    auto members = request.container != 0 ? member_ends(*inputs.query, target, request.container)
                                          : std::vector<index::LineColumn>();
    // The text goes past what it needs there: the file's includes, a
    // module's declaration, the declarations of the names it uses and the
    // definitions of the classes it needs complete; and not out of a
    // module's purview.
    std::uint32_t after = 0;
    auto end = static_cast<std::uint32_t>(content.size());
    for(const auto& module: lexical.modules) {
        if(module.kind == LexicalInfo::ModuleDeclaration::Kind::Declaration) {
            after = module.keyword.end;
        } else if(module.kind == LexicalInfo::ModuleDeclaration::Kind::PrivateFragment) {
            end = module.keyword.begin;
        }
    }
    for(const auto& directive: lexical.directives) {
        if(directive.kind == LexicalInfo::Directive::Kind::Include) {
            after = std::max(after, directive.range.end);
        }
    }
    for(const auto& each: request.after) {
        if(inputs.query->file_table().intern(Spelling::absolute(each.path)) == target) {
            after = std::max(after, each.offset);
        }
    }
    if(auto defined = last_definition(inputs, target, request.complete)) {
        after = std::max(
            after,
            positions.offset(defined->position(PositionEncoding::UTF8), PositionEncoding::UTF8)
                .value_or(static_cast<std::uint32_t>(content.size())));
    }
    // After the last definition with a body, one `= default` ending before
    // its `;`, that every configuration compiles. The text is spelled for
    // the scope there, the file's or a block of the namespace it is spelled
    // for.
    for(const auto& member_end: views::reverse(members)) {
        auto offset =
            positions.offset(member_end.position(PositionEncoding::UTF8), PositionEncoding::UTF8);
        if(!offset || *offset == 0 || *offset < after || content[*offset - 1] != '}' ||
           action::in_conditional(lexical, *offset)) {
            continue;
        }
        const action::NamespaceBlock* in = nullptr;
        if(!request.scope.empty()) {
            if(!blocks) {
                break;
            }
            for(const auto& block: *blocks) {
                if(block.begin < *offset && *offset <= block.close &&
                   (!in || in->begin < block.begin)) {
                    in = &block;
                }
            }
            if(in && !ranges::equal(in->names, request.scope)) {
                continue;
            }
        }
        // The definition it follows ends in its own line break.
        return PlacedEdit{
            .begin = member_end,
            .end = member_end,
            .text =
                "\n\n" + llvm::StringRef(format(joined(pieces, in != nullptr))).rtrim('\n').str(),
        };
    }
    const action::NamespaceBlock* block = nullptr;
    if(!request.scope.empty() && blocks) {
        for(const auto& each: *blocks) {
            if(each.begin > after && each.close < end && ranges::equal(each.names, request.scope)) {
                block = &each;
            }
        }
    }
    bool declares = request.destination == Destination::InterfaceUnits;
    if(block) {
        auto inserted = action::before_brace(
            content,
            block->close,
            "\n" + format(joined(pieces, true, declares && !block->exported ? "export " : "")));
        auto point = at(inserted.range.begin);
        return PlacedEdit{.begin = point, .end = point, .text = std::move(inserted.text)};
    }
    auto text_end = static_cast<std::uint32_t>(content.size());
    if(end < text_end) {
        auto offset = line_begin(content, end);
        auto point = at(offset);
        return PlacedEdit{.begin = point,
                          .end = point,
                          .text = format(joined(pieces, false)) + "\n"};
    }
    auto point = at(text_end);
    return PlacedEdit{
        .begin = point,
        .end = point,
        .text = (content.empty() || content.ends_with('\n') ? "\n" : "\n\n") +
                format(joined(pieces, false)),
    };
}

/// The files an InsertionRequest's destination names, best first.
std::vector<Fid> destinations(const InsertionRequest& request, const ResolveInputs& inputs) {
    std::vector<Fid> files;
    if(request.destination == Destination::Host) {
        if(inputs.host.valid()) {
            files.push_back(inputs.host);
        }
        return files;
    }
    auto kind = request.destination == Destination::ImplementationUnits
                    ? ModuleUnit::Kind::Implementation
                    : ModuleUnit::Kind::Interface;
    for(const auto& unit: inputs.module_units(request.module)) {
        if(unit.kind == kind) {
            files.push_back(unit.file);
        }
    }
    return files;
}

/// The actions an InsertionRequest resolves to: one per file of its
/// destination that reads what the text names, the first three, each
/// with the action's own edits.
void insert(ResolvedAction action,
            InsertionRequest request,
            const ResolveInputs& inputs,
            std::vector<ResolvedAction>& resolved) {
    auto pieces = kept_pieces(std::move(request.pieces), inputs.query, inputs.file);
    if(pieces.empty()) {
        return;
    }
    // A run without a project knows no file to place them in.
    bool known = inputs.query && (request.destination == Destination::Host
                                      ? inputs.host.valid()
                                      : static_cast<bool>(inputs.module_units));
    if(!known) {
        for(const auto& piece: pieces) {
            action.unplaced.push_back(piece.text);
        }
        resolved.push_back(std::move(action));
        return;
    }
    constexpr std::size_t limit = 3;
    std::size_t placed = 0;
    for(auto target: destinations(request, inputs)) {
        if(placed == limit) {
            break;
        }
        if(!reads_all(inputs, target, request.reads) ||
           declares_other(inputs, target, request.names) ||
           !defines_all(inputs, target, request.defines)) {
            continue;
        }
        auto path = inputs.query->file_table().resolve(target).str();
        auto other = inputs.other(path);
        auto edit = placement_in(request, pieces, target, path, other, inputs);
        if(!edit) {
            continue;
        }
        auto each = action;
        each.title = std::format("{} {} {}",
                                 action.title,
                                 request.moves ? "to" : "in",
                                 path::filename(other.shown));
        each.changes.push_back({.path = std::move(path), .edits = {std::move(*edit)}});
        resolved.push_back(std::move(each));
        placed += 1;
    }
}

/// The worker's edits of other files, placed in their text now; false
/// when one holds another text than the one the compile read.
bool place_elsewhere(llvm::ArrayRef<FileEdits> elsewhere,
                     const ResolveInputs& inputs,
                     std::vector<FileChange>& changes) {
    for(const auto& edits: elsewhere) {
        auto* text = inputs.text(edits.path);
        if(!text || text->hash() != edits.hash) {
            return false;
        }
        auto positions = text->positions();
        FileChange change{.path = edits.path};
        for(const auto& edit: edits.edits) {
            change.edits.push_back({
                .begin = *index::line_column(positions, edit.range.begin),
                .end = *index::line_column(positions, edit.range.end),
                .text = edit.text,
            });
        }
        changes.push_back(std::move(change));
    }
    return true;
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

/// Edits of files as an LSP code action.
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
        ResolvedAction base{
            .title = std::move(action.title),
            .kind = std::move(action.kind),
            .edits = std::move(action.edits),
        };
        if(!place_elsewhere(action.elsewhere, inputs, base.changes)) {
            continue;
        }
        if(!action.index) {
            resolved.push_back(std::move(base));
            continue;
        }
        if(auto* request = std::get_if<DefineRequest>(&*action.index)) {
            auto kept = kept_pieces(std::move(request->pieces), inputs.query, inputs.file);
            if(kept.empty()) {
                continue;
            }
            if(!request->opens_fragment_of.empty() && inputs.module_units &&
               !inputs.module_units(request->opens_fragment_of).empty()) {
                continue;
            }
            // Formatted on their own, the text and the edits around it
            // would each reformat the lines they share.
            base.edits.push_back({
                request->range,
                request->before + joined(kept, false) + request->after,
            });
            base.edits = format_edits(inputs.path, inputs.content, std::move(base.edits));
            ranges::sort(base.edits, {}, [](const TextReplacement& edit) {
                return edit.range.begin;
            });
            resolved.push_back(std::move(base));
        } else if(auto* request = std::get_if<InsertionRequest>(&*action.index)) {
            insert(std::move(base), std::move(*request), inputs, resolved);
        } else {
            reach_name(std::get<UnresolvedNameRequest>(*action.index),
                       base.kind,
                       inputs,
                       reached,
                       resolved);
        }
    }
    return resolved;
}

auto to_protocol(
    std::vector<ResolvedAction> actions,
    const PositionMap& positions,
    PositionEncoding encoding,
    const protocol::OptionalVersionedTextDocumentIdentifier& focus,
    llvm::function_ref<protocol::OptionalVersionedTextDocumentIdentifier(llvm::StringRef path)>
        document) -> std::vector<protocol::CodeAction> {
    std::vector<protocol::CodeAction> result;
    for(auto& action: actions) {
        if(!action.unplaced.empty()) {
            continue;
        }
        std::vector<protocol::TextDocumentEdit> changes;
        if(!action.edits.empty()) {
            auto edits = to_protocol(action.edits, positions, encoding);
            if(!edits) {
                continue;
            }
            auto& change = changes.emplace_back();
            change.text_document = focus;
            for(auto& edit: *edits) {
                change.edits.emplace_back(std::move(edit));
            }
        }
        for(auto& other: action.changes) {
            auto& change = changes.emplace_back();
            change.text_document = document(other.path);
            for(auto& edit: other.edits) {
                change.edits.emplace_back(protocol::TextEdit{
                    .range = {edit.begin.position(encoding), edit.end.position(encoding)},
                    .new_text = std::move(edit.text),
                });
            }
        }
        result.push_back(
            to_protocol(std::move(action.title), std::move(action.kind), std::move(changes)));
    }
    return result;
}

}  // namespace clice::feature
