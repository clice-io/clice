module clice;

import :feature.code_actions;
import :feature.code_actions.action;
import :feature.code_actions.change_signature;
import :feature.formatting;
import :feature.protocol;
import :index.query;
import :index.query.locate;
import :index.query.reach;
import :index.query.site;
import :index.search.locator;
import :index.shard;
import :index.symbol;
import :semantic.symbol;
import :support.text;
import :syntax.lexer;
import :syntax.lexical_scan;
import :syntax.source_text;
import :vfs.file_system;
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
/// into the project index. One in the body of a class there, a pimpl's
/// `struct Widget::Impl { void run() {} };`, ends where text at file
/// scope cannot go.
std::vector<index::LineColumn> member_ends(const index::IndexQuery& query,
                                           Fid file,
                                           std::uint64_t container) {
    auto source = query.serving(file);
    if(!source) {
        return {};
    }
    std::vector<LocalSourceRange> classes;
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
        if(symbol->kind == SymbolKind::Class || symbol->kind == SymbolKind::Struct ||
           symbol->kind == SymbolKind::Union) {
            classes.push_back(extent->range);
        } else if(index::is_function(symbol->kind) &&
                  ranges::contains(query.container_chain(hash, source->file),
                                   container,
                                   &index::SymbolInfo::hash)) {
            members.push_back(std::move(*extent));
        }
        return true;
    });
    std::erase_if(members, [&](const index::Site& member) {
        for(auto body: classes) {
            if(body.contains(member.range)) {
                return true;
            }
        }
        return false;
    });
    ranges::sort(members, {}, [](const index::Site& member) { return member.range.begin; });
    return ranges::to<std::vector>(members | views::transform(&index::Site::end));
}

/// Where an InsertionRequest's pieces go in `target`, shown and formatted
/// as `other` says: after the last definition of a member of its
/// container with a body, at file scope or in a block of its namespace,
/// past the file's includes, else at the end of the last block of its
/// namespace past them, in a module's purview, else at the end of the file
/// or of the purview.
std::optional<FileEdits> placement_in(const InsertionRequest& request,
                                      llvm::ArrayRef<DefinitionPiece> pieces,
                                      Fid target,
                                      llvm::StringRef path,
                                      const OtherFile& other,
                                      const ResolveInputs& inputs) {
    auto format = [&](std::string text) {
        return format_snippet(other.style_path, text);
    };
    auto* read = inputs.text_of(target);
    if(!read) {
        return std::nullopt;
    }
    auto& text = *read;
    auto content = text.text();
    const auto& lexical = text.lexical();
    auto positions = text.positions();
    auto insertion = [&](std::uint32_t offset, std::string inserted) {
        return FileEdits{
            .path = path.str(),
            .hash = vfs::content_hash(content),
            .edits = {{{offset, offset}, std::move(inserted)}},
        };
    };
    auto blocks = action::namespace_blocks(content, lexical);
    auto members = request.container != 0 ? member_ends(*inputs.query, target, request.container)
                                          : std::vector<index::LineColumn>();
    // The text goes past the file's includes and a module's declaration,
    // and not out of a module's purview.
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
        return insertion(
            *offset,
            "\n\n" + llvm::StringRef(format(joined(pieces, in != nullptr))).rtrim('\n').str());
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
        return insertion(inserted.range.begin, std::move(inserted.text));
    }
    auto text_end = static_cast<std::uint32_t>(content.size());
    if(end < text_end) {
        return insertion(line_begin(content, end), format(joined(pieces, false)) + "\n");
    }
    return insertion(text_end,
                     (content.empty() || content.ends_with('\n') ? "\n" : "\n\n") +
                         format(joined(pieces, false)));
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
/// destination, the first three, each with the action's own edits.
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
        each.files.push_back(std::move(*edit));
        resolved.push_back(std::move(each));
        placed += 1;
    }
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
    auto already_imported = [&](llvm::StringRef module) {
        return request.importer && request.importer->imports_reach(module);
    };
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
    // Standard library headers with no providing module (C mode, standard
    // macros, `<atomic>` globals) never resolve through module exports.
    if(request.standard_header && request.standard_module.empty()) {
        include(*request.standard_header);
        return;
    }
    // The symbols spelling the name exactly in its scope, with the module
    // reaching each.
    std::vector<std::pair<index::SymbolHash, index::ModuleReach>> named;
    if(inputs.query) {
        index::Locator symbol_query;
        symbol_query.mode = index::Locator::Mode::Exact;
        symbol_query.pattern = request.name;
        symbol_query.absolute = request.absolute || request.standard_header.has_value();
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
    // module re-exporting it as any other name, else the project's or
    // toolchain's standard module (`std` or `std.compat`).
    if(request.standard_header) {
        auto exported =
            ranges::find_if(named, [](const auto& each) { return !each.second.module.empty(); });
        auto reach = exported != named.end() ? exported->second : index::ModuleReach{};
        if(reach.module.empty() &&
           ((inputs.graph && !inputs.graph->lookup_module(request.standard_module).empty()) ||
            (inputs.has_std_module && inputs.has_std_module(request.standard_module)))) {
            reach.module = request.standard_module;
        }
        if(already_imported(request.standard_module) || already_imported(reach.module)) {
            if(!request.inferred_scope) {
                include(*request.standard_header);
            }
            return;
        }
        if(!imported(reach) || request.standard_module == "std.compat") {
            include(*request.standard_header);
        }
        return;
    }
    for(const auto& [symbol, reach]: named) {
        if(already_imported(reach.module) || imported(reach) || reach.module_only ||
           !inputs.include_argument) {
            continue;
        }
        bool skip_toolchain = false;
        if(request.skip_toolchain_scope) {
            auto chain = inputs.query->container_chain(symbol, inputs.file);
            skip_toolchain = request.skip_toolchain_scope->empty()
                                 ? chain.empty()
                                 : (chain.size() == 1 && chain.front().name == "std");
        }
        for(auto header: index::declaring_headers(*inputs.query, symbol, inputs.file)) {
            if(auto argument = inputs.include_argument(header, skip_toolchain)) {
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
    std::vector<index::Site> uses;
    for(auto symbol: request.symbols) {
        for(auto kind: {RelationKind::Reference, RelationKind::Candidate, RelationKind::Guess}) {
            for(auto& site: query.sites(symbol, file, kind)) {
                if(site.file == file || ranges::any_of(own, [&](const index::Site& extent) {
                       return extent.file == site.file && extent.range.contains(site.range);
                   })) {
                    continue;
                }
                uses.push_back(std::move(site));
            }
        }
    }
    index::dedup_sites(uses);
    ranges::sort(uses, {}, index::site_key);
    return uses;
}

bool spells_word(llvm::StringRef text, llvm::StringRef name) {
    for(auto at = text.find(name); at != llvm::StringRef::npos; at = text.find(name, at + 1)) {
        auto end = at + name.size();
        if((at == 0 || !clang::isAsciiIdentifierContinue(text[at - 1])) &&
           (end == text.size() || !clang::isAsciiIdentifierContinue(text[end]))) {
            return true;
        }
    }
    return false;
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
    for(auto file: query.outdated_files()) {
        auto* text = file == inputs.file ? nullptr : inputs.text_of(file);
        if(!text) {
            continue;
        }
        for(llvm::StringRef name: names) {
            if(spells_word(text->text(), name)) {
                return std::format("{} changed since it was indexed",
                                   query.file_table().display(file));
            }
        }
    }
    return std::nullopt;
}

struct Removals {
    bool add(const index::IndexSource& source, const index::Relation& relation) {
        if(source.file == file) {
            return true;
        }
        auto extent = index::extent_of(source, relation);
        if(!extent) {
            error = std::format("the declaration of {} in {} cannot be removed alone",
                                subject,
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
                                subject,
                                path::filename(source.path));
            return false;
        }
        auto path = query.file_table().resolve(source.file).str();
        auto entry = ranges::find(files, path, &FileEdits::path);
        if(entry == files.end()) {
            entry = files.insert(files.end(),
                                 FileEdits{.path = path, .hash = vfs::content_hash(*text)});
        }
        entry->edits.push_back({*removed, ""});
        return true;
    }

    const index::IndexQuery& query;
    llvm::StringRef subject;
    Fid file;
    const clang::LangOptions& dialect;
    std::vector<FileEdits> files{};
    llvm::DenseSet<std::pair<Fid, std::uint32_t>> seen{};
    std::optional<std::string> error;
};

/// The removal of the declarations and definitions of a UsesRequest's
/// symbols in the files other than the focus file, each with the lines it
/// owns, with the comments above it; the error says why one cannot be
/// removed.
std::expected<std::vector<FileEdits>, std::string>
    removals_elsewhere(const index::IndexQuery& query, const UsesRequest& request, Fid file) {
    Removals removals{
        .query = query,
        .subject = request.subject,
        .file = file,
        .dialect = raw_dialect(clang::Language::CXX, clang::LangStandard::lang_cxx26),
    };
    for(auto symbol: request.symbols) {
        for(auto kind: {RelationKind::Declaration, RelationKind::Definition}) {
            query.for_each_relation(
                symbol,
                file,
                kind,
                index::IndexQuery::Order::LiveFirst,
                {},
                [&](const index::IndexSource& source, const index::Relation& relation) {
                    return removals.add(source, relation);
                });
            if(removals.error) {
                return std::unexpected(std::move(*removals.error));
            }
        }
    }
    for(auto& entry: removals.files) {
        ranges::sort(entry.edits, {}, [](const TextReplacement& edit) { return edit.range.begin; });
    }
    return std::move(removals.files);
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
        if(auto* request = action.index ? std::get_if<UsesRequest>(&*action.index) : nullptr) {
            auto uses = std::move(*request);
            resolved.push_back(resolve_uses(std::move(action), uses, inputs));
            continue;
        }
        ResolvedAction base{
            .title = std::move(action.title),
            .kind = std::move(action.kind),
            .edits = std::move(action.edits),
            .files = std::move(action.files),
            .disabled = std::move(action.disabled),
        };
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
        } else if(auto* request = std::get_if<SignatureRequest>(&*action.index)) {
            if(!inputs.before_edit) {
                continue;
            }
            auto scope = *inputs.scope;
            scope.units_pending = inputs.units_pending;
            auto change = plan_signature_change(*request,
                                                {
                                                    .query = *inputs.before_edit,
                                                    .files = *inputs.files,
                                                    .file = inputs.file,
                                                    .path = inputs.path,
                                                    .content = inputs.content,
                                                    .scope = scope,
                                                });
            if(!change) {
                continue;
            }
            base.edits = std::move(change->focus);
            base.files = std::move(change->others);
            if(!change->refusal.empty()) {
                base.disabled = std::move(change->refusal);
            }
            base.notice = std::move(change->notice);
            resolved.push_back(std::move(base));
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

auto to_protocol(std::vector<ResolvedAction> actions,
                 const PositionMap& positions,
                 PositionEncoding encoding,
                 const protocol::OptionalVersionedTextDocumentIdentifier& focus,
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
        if(!action.unplaced.empty()) {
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
