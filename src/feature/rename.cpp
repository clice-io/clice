module clice;

import :feature.hierarchy;
import :feature.navigation;
import :feature.protocol;
import :feature.rename;
import :index.query.locate;
import :index.query.site;
import :index.search.locator;
import :semantic.identity;
import :syntax.lexer;
import :syntax.source_text;

namespace clice::feature {

namespace {

/// The name a symbol's declarations write: an Objective-C category's own,
/// which the index names after its class (`Shape(Extras)`); empty for a
/// class extension (`Shape()`). No other named class's name ends in `)`.
llvm::StringRef written_name(const index::SymbolInfo& symbol) {
    llvm::StringRef name = symbol.name;
    if(symbol.kind == SymbolKind::Class && name.ends_with(")")) {
        return name.drop_back().rsplit('(').second;
    }
    return name;
}

/// The offsets in `text[begin, end)` where `name` stands as a whole
/// identifier.
llvm::SmallVector<std::uint32_t, 1>
    spellings(llvm::StringRef text, std::uint32_t begin, std::uint32_t end, llvm::StringRef name) {
    llvm::SmallVector<std::uint32_t, 1> found;
    for(auto at = text.find(name, begin); at != llvm::StringRef::npos && at + name.size() <= end;
        at = text.find(name, at + 1)) {
        auto after = at + name.size();
        if((at == 0 || !is_identifier_char(text[at - 1])) &&
           (after == text.size() || !is_identifier_char(text[after]))) {
            found.push_back(static_cast<std::uint32_t>(at));
        }
    }
    return found;
}

/// The site of the `length` bytes at `offset` in `text`, for a token no
/// relation spans.
index::Site token_site(SourceText& text,
                       Fid file,
                       llvm::StringRef path,
                       std::uint32_t offset,
                       std::uint32_t length) {
    return *index::site_of(file, path, text.positions(), {offset, offset + length});
}

/// The line holding `offset`, trimmed, for a preview.
std::string preview_line(SourceText& text, std::uint32_t offset) {
    return index::line_at(text.positions(), offset).trim().str();
}

bool class_like(SymbolKind kind) {
    return kind == SymbolKind::Class || kind == SymbolKind::Struct || kind == SymbolKind::Union;
}

/// Whether an identifier names the symbol, so that a rename may change it.
bool renamable(SymbolKind kind) {
    switch(kind) {
        case SymbolKind::Namespace:
        case SymbolKind::Class:
        case SymbolKind::Struct:
        case SymbolKind::Union:
        case SymbolKind::Enum:
        case SymbolKind::Type:
        case SymbolKind::Field:
        case SymbolKind::EnumMember:
        case SymbolKind::Function:
        case SymbolKind::Method:
        case SymbolKind::Variable:
        case SymbolKind::Parameter:
        case SymbolKind::Label:
        case SymbolKind::Concept:
        case SymbolKind::Operator:
        case SymbolKind::Protocol: return true;
        default: return false;
    }
}

/// What the instantiations resolve the name at `offset` to
/// (IndexQuery::instantiated_at), but the constructors they call by a
/// type's name, which tell nothing of the type the name writes.
std::optional<index::IndexQuery::Cursor> instantiated_names(const index::IndexQuery& query,
                                                            Fid file,
                                                            std::uint32_t offset) {
    auto cursor = query.instantiated_at(file, offset);
    if(!cursor) {
        return std::nullopt;
    }
    llvm::erase_if(cursor->symbols, [&](index::SymbolHash symbol) {
        auto info = query.symbol_info(symbol, file);
        return info && index::name_form(info->flags) == index::NameForm::Constructor;
    });
    if(cursor->symbols.empty()) {
        return std::nullopt;
    }
    return cursor;
}

bool function_like(SymbolKind kind) {
    return kind == SymbolKind::Function || kind == SymbolKind::Method;
}

std::string where(const index::Site& site) {
    return std::format("{}:{}", site.path, site.begin.line + 1);
}

/// Every symbol named `name` exactly, however many.
std::vector<index::IndexQuery::Located> all_named(const index::IndexQuery& query,
                                                  llvm::StringRef name) {
    index::Locator exact{.mode = index::Locator::Mode::Exact, .pattern = name.str()};
    for(std::uint32_t limit = 256;; limit *= 4) {
        auto hits = index::search(query, exact, limit);
        if(hits.size() < limit) {
            return hits;
        }
    }
}

/// The newest dialect of each language.
const clang::LangOptions& cxx() {
    return raw_dialect(clang::Language::CXX, clang::LangStandard::lang_cxx26);
}

const clang::LangOptions& c() {
    return raw_dialect(clang::Language::C, clang::LangStandard::lang_c23);
}

/// Why a rename cannot reach a macro whose `#define` the index does not
/// serve: the compile command or the compiler defines it (`-DNAME`,
/// `__GNUC__`), or the file defining it moved on since it was indexed.
std::string unplaced_macro(const index::SymbolInfo& macro) {
    if(index::has_flag(macro.flags, index::SymbolFlags::HasDefinition)) {
        return std::format("the file defining `{}` changed since it was indexed", macro.name);
    }
    return std::format(
        "the compile command or the compiler defines `{}`, which a rename cannot change",
        macro.name);
}

/// The rename target of a macro: the definitions of its name a rename of
/// it changes too (RenameTarget). A use resolving to one the command line
/// gives as well, which no rename can change, refuses it.
std::expected<RenameTarget, std::string> macro_target(const index::IndexQuery& query,
                                                      const index::IndexQuery::Located& named) {
    llvm::StringRef name = named.symbol.name;
    if(!named.site.file.valid()) {
        return std::unexpected(unplaced_macro(named.symbol));
    }
    auto in_system_header = [&](const index::IndexQuery::Located& macro) {
        return index::has_flag(macro.symbol.flags, index::SymbolFlags::SystemHeader);
    };
    if(in_system_header(named)) {
        return std::unexpected(
            std::format("`{}` is defined in a system header", std::string_view(name)));
    }
    auto definitions = all_named(query, name);
    std::erase_if(definitions, [](const index::IndexQuery::Located& hit) {
        return hit.symbol.kind != SymbolKind::Macro;
    });

    RenameTarget target{.symbol = named};
    llvm::DenseSet<index::SymbolHash> seen{named.symbol.hash};
    // The files defining or using one of them.
    llvm::DenseSet<Fid> tied;
    std::vector<index::IndexQuery::Located> pending{named};
    while(!pending.empty()) {
        auto next = std::move(pending.back());
        pending.pop_back();
        for(auto kind: {RelationKind::Definition, RelationKind::Reference}) {
            for(auto& site: query.sites(next.symbol.hash, next.site.file, kind)) {
                tied.insert(site.file);
                auto cursor = query.symbol_at(site.file, site.range.begin);
                if(!cursor) {
                    continue;
                }
                for(auto other: cursor->symbols) {
                    auto info = query.symbol_info(other, site.file);
                    if(!info || info->kind != SymbolKind::Macro || info->name != name ||
                       !seen.insert(other).second) {
                        continue;
                    }
                    auto located = query.resolve(other, site.file);
                    if(!located) {
                        return std::unexpected(
                            std::format("`{}` at {} is, in some units, another macro: {}",
                                        std::string_view(name),
                                        where(site),
                                        unplaced_macro(*info)));
                    }
                    if(in_system_header(*located)) {
                        return std::unexpected(
                            std::format("`{}` at {} is also defined in a system header",
                                        std::string_view(name),
                                        where(site)));
                    }
                    pending.push_back(std::move(*located));
                }
            }
        }
        target.group.push_back(std::move(next));
        for(auto& definition: definitions) {
            if(tied.contains(definition.site.file) && seen.insert(definition.symbol.hash).second) {
                pending.push_back(definition);
            }
        }
    }
    return target;
}

}  // namespace

std::optional<std::string> invalid_identifier(llvm::StringRef name) {
    std::string text = name.str();
    Lexer lexer(text, cxx());
    auto token = lexer.advance();
    if(!token.is_identifier() || token.range.begin != 0 || token.range.end != text.size() ||
       !lexer.advance().is_eof()) {
        return std::format("`{}` is not an identifier", std::string_view(name));
    }
    for(auto* options: {&c(), &cxx()}) {
        if(keyword_kind(name, keywords(*options)) != clang::tok::identifier) {
            return std::format("`{}` is a keyword", std::string_view(name));
        }
    }
    return std::nullopt;
}

std::expected<RenameTarget, std::string> rename_target(const index::IndexQuery& serving,
                                                       const index::IndexQuery::Located& named) {
    auto& symbol = named.symbol;
    if(symbol.kind == SymbolKind::Macro) {
        return macro_target(serving, named);
    }
    auto query = serving.written_only();
    // LIMITATION: an Objective-C property is not renamed: its getter and
    // setter, their messages and dot syntax, and the instance variable it
    // synthesizes would rename with it. Whoever renames a property gets the
    // refusal.
    if(symbol.kind == SymbolKind::Property) {
        return std::unexpected(std::format(
            "renaming the Objective-C property `{}` is not supported: its accessors and the "
            "instance variable it synthesizes would have to change with it",
            symbol.name));
    }
    if(!renamable(symbol.kind)) {
        return std::unexpected(std::format("`{}` cannot be renamed", symbol.name));
    }
    if(index::has_flag(symbol.flags, index::SymbolFlags::Unnamed) || written_name(symbol).empty()) {
        return std::unexpected(std::format("{} has no name to rename", symbol.name));
    }

    auto root = named;
    switch(index::name_form(symbol.flags)) {
        case index::NameForm::Identifier: break;
        case index::NameForm::Constructor:
        case index::NameForm::Destructor: {
            auto owner = query.resolve(symbol.parent, named.site.file);
            if(!owner) {
                return std::unexpected(
                    std::format("the class of `{}` is not indexed", symbol.name));
            }
            root = std::move(*owner);
            break;
        }
        case index::NameForm::Other: {
            auto deduced =
                query.located_targets(symbol.hash, named.site.file, RelationKind::TypeDefinition);
            if(deduced.empty()) {
                return std::unexpected(std::format("`{}` cannot be renamed", symbol.name));
            }
            root = std::move(deduced.front());
            break;
        }
        // LIMITATION: an Objective-C method is not renamed: its selector's
        // pieces would rename in every method a message to `id` may reach,
        // overrides and protocol requirements among them. Whoever renames a
        // method gets the refusal.
        case index::NameForm::Selector: {
            return std::unexpected(std::format(
                "renaming the Objective-C method `{}` is not supported: every method its "
                "messages may reach would have to change with it",
                symbol.name));
        }
        case index::NameForm::Conversion:
        case index::NameForm::Operator:
        case index::NameForm::Literal: {
            return std::unexpected(
                std::format("`{}` is named by the language, not by an identifier", symbol.name));
        }
    }
    if(index::has_flag(root.symbol.flags, index::SymbolFlags::Specialization)) {
        auto primaries =
            query.located_targets(root.symbol.hash, root.site.file, RelationKind::Primary);
        if(!primaries.empty()) {
            root = std::move(primaries.front());
        }
    }
    if(index::has_flag(root.symbol.flags, index::SymbolFlags::SystemHeader)) {
        return std::unexpected(
            std::format("`{}` is declared in a system header", root.symbol.display_name()));
    }
    if(index::has_flag(root.symbol.flags, index::SymbolFlags::SpelledInMacro)) {
        return std::unexpected(std::format("every declaration of `{}` is spelled by a macro",
                                           root.symbol.display_name()));
    }
    // `@synthesize width;` binds the instance variable by its property's
    // name: one token names both.
    if(root.symbol.kind == SymbolKind::Field && !index::locate(query,
                                                               {.mode = index::Locator::Mode::Exact,
                                                                .pattern = root.symbol.name,
                                                                .kinds = {SymbolKind::Property}})
                                                     .empty()) {
        for(auto& site: query.sites(root.symbol.hash, root.site.file, RelationKind::Reference)) {
            auto cursor = query.symbol_at(site.file, site.range.begin);
            if(cursor && ranges::any_of(cursor->symbols, [&](index::SymbolHash hash) {
                   auto info = query.symbol_info(hash, site.file);
                   return info && info->kind == SymbolKind::Property;
               })) {
                return std::unexpected(
                    std::format("an `@synthesize` binds `{0}` by the name of its property, which a "
                                "rename would change too; write `@synthesize {0} = {0};` first",
                                root.symbol.name));
            }
        }
    }

    RenameTarget target{.symbol = root};
    llvm::DenseSet<index::SymbolHash> seen;
    std::vector<index::IndexQuery::Located> pending{root};
    while(!pending.empty()) {
        auto next = std::move(pending.back());
        pending.pop_back();
        if(!seen.insert(next.symbol.hash).second) {
            continue;
        }
        auto follow = [&](RelationKind kind) {
            pending.append_range(query.located_targets(next.symbol.hash, next.site.file, kind));
        };
        follow(RelationKind::Specialization);
        if(class_like(next.symbol.kind)) {
            follow(RelationKind::Constructor);
            follow(RelationKind::Destructor);
            follow(RelationKind::Guide);
        } else if(next.symbol.kind == SymbolKind::Method &&
                  index::name_form(next.symbol.flags) == index::NameForm::Identifier) {
            // A destructor overriding another names its own class.
            follow(RelationKind::Interface);
            follow(RelationKind::Implementation);
        }
        target.group.push_back(std::move(next));
    }
    return target;
}

std::expected<CursorRename, std::string> rename_at(const index::IndexQuery& serving,
                                                   const index::IndexQuery::Cursor& resolved) {
    auto query = serving.written_only();
    auto file = resolved.site.file;
    auto offset = resolved.site.range.begin;
    auto cursor = query.symbol_at(file, offset);
    if(cursor) {
        cursor->symbols = ranges::to<llvm::SmallVector<index::SymbolHash, 1>>(
            written_symbols(query, *cursor) | views::transform(&index::IndexQuery::Target::symbol));
    }
    // A dependent name in a template (`value.print()`) is what its
    // instantiations resolve it to, whatever the resolver guesses.
    bool guessed =
        cursor && ranges::all_of(cursor->symbols, [&](index::SymbolHash symbol) {
            return query.relates_at(file, cursor->site.range, symbol, RelationKind::Guess);
        });
    if(!cursor || guessed) {
        cursor = instantiated_names(serving, file, offset);
        if(!cursor) {
            return std::unexpected(
                guessed ? "no instantiation the index saw resolves the name here; rename from a "
                          "declaration"
                        : "what the name here refers to differs from one instantiation or macro "
                          "expansion to the next; rename from a declaration");
        }
    }
    std::optional<RenameTarget> found;
    std::string refused;
    for(auto& named: query.resolve_at(*cursor)) {
        auto target = rename_target(serving, named);
        if(!target) {
            refused = std::move(target.error());
            continue;
        }
        if(found) {
            // Linked symbols — a macro's definitions, overrides, a
            // template's specializations — are one rename.
            if(!ranges::contains(
                   found->group,
                   target->symbol.symbol.hash,
                   [](const index::IndexQuery::Located& member) { return member.symbol.hash; })) {
                std::array names{query.qualified_name(found->symbol.symbol.hash, file),
                                 query.qualified_name(target->symbol.symbol.hash, file)};
                ranges::sort(names);
                return std::unexpected(std::format(
                    "the name here resolves to `{}` and `{}`; rename them to one name in one "
                    "list of renames, or one of them from its declaration",
                    names[0],
                    names[1]));
            }
            continue;
        }
        found = std::move(*target);
    }
    if(!found && refused.empty()) {
        for(auto symbol: cursor->symbols) {
            auto info = query.symbol_info(symbol, cursor->site.file);
            if(!info) {
                continue;
            }
            if(info->kind == SymbolKind::Macro) {
                return std::unexpected(unplaced_macro(*info));
            }
            // An instance variable an Objective-C property synthesizes, for one.
            return std::unexpected(
                std::format("`{}` has no declaration in the index to rename", info->name));
        }
    }
    if(!found) {
        return std::unexpected(refused.empty() ? "no symbol here to rename" : refused);
    }

    auto& site = cursor->site;
    auto text = query.serving_text(site.file);
    if(!text) {
        return std::unexpected(std::format("{} changed since it was indexed", site.path));
    }
    auto name = written_name(found->symbol.symbol);
    auto offsets = spellings(*text, site.range.begin, site.range.end, name);
    if(offsets.empty()) {
        return std::unexpected(
            std::format("no name of `{}` is written here", std::string_view(name)));
    }
    SourceText source(*text, cxx());
    auto token = token_site(source, site.file, site.path, offsets.front(), name.size());
    return CursorRename{.target = std::move(*found), .token = std::move(token)};
}

namespace {

/// A file the index holds whose text moved on since it was indexed, and
/// the names of a rename, or of a batch, its text spells now, each with
/// whether some spelling stands in a preprocessor directive.
struct Outdated {
    Fid file;
    std::string path;
    llvm::StringMap<bool> spelled;
};

/// The outdated files (IndexQuery::outdated_files) a rename may edit that
/// spell any of `names` as an identifier now.
std::vector<Outdated> outdated_files(const index::IndexQuery& query,
                                     FileTable& files,
                                     const RenameScope& scope,
                                     const llvm::StringSet<>& names) {
    std::vector<Outdated> outdated;
    for(auto file: query.outdated_files()) {
        auto path = files.resolve(file);
        if(!scope.editable(path)) {
            continue;
        }
        auto text = scope.read(path);
        if(!text || ranges::none_of(names.keys(), [&](llvm::StringRef name) {
               return llvm::StringRef(*text).contains(name);
           })) {
            continue;
        }
        Outdated entry{.file = file, .path = files.display(file)};
        SourceText source(*text, cxx());
        bool directive = false;
        for(auto& token: source.lexical().tokens) {
            if(token.is_directive_hash()) {
                directive = true;
            } else if(token.is_eod()) {
                directive = false;
            }
            if(auto name = token.text(*text); token.is_identifier() && names.contains(name)) {
                entry.spelled[name] |= directive;
            }
        }
        if(!entry.spelled.empty()) {
            outdated.push_back(std::move(entry));
        }
    }
    return outdated;
}

struct Planner {
    /// The text every entry of a file indexes, and its positions.
    struct Text {
        std::optional<std::string> text;
        std::optional<SourceText> source;
    };

    /// Another renamable symbol of the old name the token names too, and
    /// how: an instantiation or a variant of a shared header compiled under
    /// other definitions names it for certain, and the token can neither
    /// change nor stay; an overload a dependent call leaves open may be the
    /// one it calls. A guess names nothing.
    struct Shared {
        index::SymbolHash symbol;
        bool certain;
    };

    const index::IndexQuery& serving;
    const index::IndexQuery& query;
    FileTable& files;
    const RenameScope& scope;
    const RenameBatch& batch;
    const llvm::DenseSet<index::SymbolHash>& group;
    RenamePlan& plan;

    llvm::DenseMap<Fid, std::unique_ptr<Text>> texts{};
    llvm::StringSet<> stale{};
    llvm::StringSet<> unindexed{};
    llvm::DenseSet<Fid> outside{};
    std::map<std::pair<Fid, std::uint32_t>, RenameEdit> edits;
    std::set<std::pair<Fid, std::uint32_t>> held;

    Text& text_of(Fid file) {
        auto& slot = texts[file];
        if(!slot) {
            slot = std::make_unique<Text>();
            slot->text = query.serving_text(file);
            if(slot->text) {
                slot->source.emplace(*slot->text, cxx());
            }
        }
        return *slot;
    }

    bool other_of_old_name(index::SymbolHash symbol, Fid file) const {
        if(group.contains(symbol)) {
            return false;
        }
        // Another rename of the batch giving a symbol the same name changes its
        // tokens alike: a token it shares with this rename's is no obstacle.
        if(auto other = batch.renamed.find(symbol);
           other != batch.renamed.end() && other->second == plan.new_name) {
            return false;
        }
        auto info = query.symbol_info(symbol, file);
        return info && info->name == plan.old_name && renamable(info->kind);
    }

    std::optional<Shared> shared_with(const index::Site& site, std::uint32_t offset) const {
        auto file = site.file;
        if(auto instantiated = instantiated_names(serving, file, offset)) {
            for(auto symbol: instantiated->symbols) {
                if(other_of_old_name(symbol, file)) {
                    return Shared{.symbol = symbol, .certain = true};
                }
            }
        }
        if(site.origin != index::SiteOrigin::Written) {
            return std::nullopt;
        }
        auto cursor = query.symbol_at(file, offset);
        if(!cursor) {
            return std::nullopt;
        }
        std::optional<Shared> candidate;
        for(auto symbol: written_symbols(query, *cursor) |
                             views::transform(&index::IndexQuery::Target::symbol)) {
            if(!other_of_old_name(symbol, file)) {
                continue;
            }
            auto range = cursor->site.range;
            if(query.relates_at(file, range, symbol, RelationKind::Candidate)) {
                candidate = candidate.value_or(Shared{.symbol = symbol, .certain = false});
            } else if(!query.relates_at(file, range, symbol, RelationKind::Guess)) {
                return Shared{.symbol = symbol, .certain = true};
            }
        }
        return candidate;
    }

    void refuse_outside(Fid file, llvm::StringRef path) {
        if(!outside.insert(file).second) {
            return;
        }
        plan.outside.push_back(
            scope.outside_folders
                ? std::format("it would change {}, and an edit made from a file outside every "
                              "workspace folder changes that file alone",
                              path)
                : std::format("it would change {}, which is not a source of the project (a system "
                              "header, a dependency or a generated file)",
                              path));
    }

    void note(const index::Site& site, std::uint32_t offset, std::string reason) {
        if(!held.insert({site.file, offset}).second) {
            return;
        }
        auto& text = text_of(site.file);
        plan.unconfirmed.push_back({
            .site = token_site(*text.source, site.file, site.path, offset, plan.old_name.size()),
            .reason = std::move(reason),
            .line = preview_line(*text.source, offset),
        });
    }

    void add_edit(const index::Site& site,
                  std::uint32_t offset,
                  index::SymbolHash symbol,
                  RelationKind kind) {
        auto file = site.file;
        auto& text = text_of(file);
        if(auto shared = shared_with(site, offset)) {
            auto name = query.qualified_name(shared->symbol, file);
            auto renamed = batch.renamed.find(shared->symbol);
            if(renamed == batch.renamed.end() && !shared->certain) {
                note(site,
                     offset,
                     std::format("the name here also refers to `{}`, another candidate of a "
                                 "dependent call",
                                 name));
                return;
            }
            if(!held.insert({file, offset}).second) {
                return;
            }
            auto token = token_site(*text.source, file, site.path, offset, plan.old_name.size());
            if(renamed != batch.renamed.end()) {
                plan.conflicts.push_back(
                    std::format("the name at {} also refers to `{}`, which another rename makes "
                                "`{}`",
                                where(token),
                                name,
                                renamed->second));
            } else if(!plan.new_name.empty()) {
                plan.conflicts.push_back(
                    std::format("the name at {} also refers to `{}` in another instantiation or "
                                "build configuration: rename both to `{}` in one list of renames",
                                where(token),
                                name,
                                plan.new_name));
            } else {
                plan.conflicts.push_back(
                    std::format("the name at {} also refers to `{}` in another instantiation or "
                                "build configuration",
                                where(token),
                                name));
            }
            return;
        }
        edits.try_emplace(
            {file, offset},
            RenameEdit{
                .site = token_site(*text.source, file, site.path, offset, plan.old_name.size()),
                .symbol = symbol,
                .kind = kind,
            });
    }

    /// The offsets of the old name a site spells; none when the file's index
    /// is not current, or the site spells another name — a keyword (the
    /// destructor `delete` runs) or a macro's invocation, which a note lists.
    llvm::SmallVector<std::uint32_t, 1> spelled_at(const index::Site& site) {
        auto& text = text_of(site.file);
        if(!text.text) {
            if(!scope.editable(files.resolve(site.file))) {
                refuse_outside(site.file, site.path);
                return {};
            }
            (query.project().shard(site.file) ? stale : unindexed).insert(site.path);
            return {};
        }
        auto offsets = spellings(*text.text, site.range.begin, site.range.end, plan.old_name);
        auto written = llvm::StringRef(*text.text).slice(site.range.begin, site.range.end);
        if(offsets.empty() && ranges::any_of(written, is_identifier_char) &&
           keyword_kind(written, keywords(cxx())) == clang::tok::identifier) {
            note(site,
                 site.range.begin,
                 std::format("the name is written here as `{}`", std::string_view(written)));
        }
        return offsets;
    }

    void collect_edits(const RenameTarget& target, bool macro) {
        const auto& root = target.symbol.symbol;
        // A constructor is called by a name of the class it constructs — its
        // own, an alias's, a class's inheriting it — whose own references hold
        // those spelling the class: its uses are no edits of their own.
        auto uses_renamed = [](const index::IndexQuery::Located& member) {
            return index::name_form(member.symbol.flags) != index::NameForm::Constructor;
        };
        // The files the rename's own entries lie in.
        llvm::DenseSet<Fid> tied;
        for(auto& member: target.group) {
            for(auto kind: {RelationKind::Definition,
                            RelationKind::Declaration,
                            RelationKind::Reference,
                            RelationKind::Candidate}) {
                if(kind == RelationKind::Reference && !uses_renamed(member)) {
                    continue;
                }
                for(auto& site: query.sites(member.symbol.hash, member.site.file, kind)) {
                    tied.insert(site.file);
                    for(auto offset: spelled_at(site)) {
                        add_edit(site, offset, member.symbol.hash, kind);
                    }
                }
            }
        }
        if(macro) {
            // The macro's name where no definition resolves it: one the files
            // defining or using the macro spell is the macro's.
            auto unresolved = EntityTable::unresolved_macro(plan.old_name);
            for(auto& site:
                query.sites(unresolved, target.symbol.site.file, RelationKind::Reference)) {
                if(!tied.contains(site.file)) {
                    if(text_of(site.file).text) {
                        note(site,
                             site.range.begin,
                             "a directive names it where no #define of it reaches, or in a block "
                             "the preprocessor skips");
                    }
                    continue;
                }
                for(auto offset: spelled_at(site)) {
                    add_edit(site, offset, root.hash, RelationKind::Reference);
                }
            }
            return;
        }
        // A name in a template is the symbol's where its instantiations
        // resolve it so; one in a #define body names something else in
        // another expansion; the resolver's guesses confirm nothing.
        for(auto& member: target.group | views::filter(uses_renamed)) {
            auto hash = member.symbol.hash;
            for(auto& site: serving.sites(hash, member.site.file, RelationKind::Reference)) {
                if(site.origin == index::SiteOrigin::Instantiation) {
                    for(auto offset: spelled_at(site)) {
                        add_edit(site, offset, hash, RelationKind::Reference);
                    }
                } else if(site.origin == index::SiteOrigin::Expansion && text_of(site.file).text &&
                          !edits.contains({site.file, site.range.begin})) {
                    note(site,
                         site.range.begin,
                         "inside a #define body, which names something else in another "
                         "expansion");
                }
            }
        }
        for(auto& member: target.group | views::filter(uses_renamed)) {
            for(auto& site:
                query.sites(member.symbol.hash, member.site.file, RelationKind::Guess)) {
                if(text_of(site.file).text && !edits.contains({site.file, site.range.begin})) {
                    note(site,
                         site.range.begin,
                         "in a template, where no instantiation the index saw resolves the name "
                         "to it");
                }
            }
        }
    }

    llvm::DenseSet<Fid> finalize_edits(const RenameTarget& target,
                                       llvm::ArrayRef<Outdated> outdated) {
        llvm::DenseSet<Fid> edited;
        for(auto& [key, edit]: edits) {
            auto file = key.first;
            if(!edited.insert(file).second) {
                continue;
            }
            auto path = files.resolve(file);
            if(!scope.editable(path)) {
                refuse_outside(file, edit.site.path);
                continue;
            }
            // The edits are offsets into the text the index was built from.
            auto current = scope.read(path);
            if(!current || *current != *text_of(file).text) {
                stale.insert(edit.site.path);
            }
        }
        // A local or a parameter is out of another file's reach but through a
        // macro it defines.
        bool function_local = target.symbol.symbol.scope == index::SymbolScope::FunctionLocal;
        for(auto& entry: outdated) {
            bool foreign = function_local && entry.file != target.symbol.site.file;
            for(llvm::StringRef name:
                std::array<llvm::StringRef, 2>{plan.old_name, plan.new_name}) {
                if(auto it = entry.spelled.find(name);
                   it != entry.spelled.end() && (!foreign || it->second)) {
                    stale.insert(entry.path);
                }
            }
        }
        if(scope.units_pending) {
            plan.warnings.push_back(
                "some units of the build are not indexed yet: what they name is not renamed");
        }

        for(auto& edit: views::values(edits)) {
            plan.edits.push_back(std::move(edit));
        }
        ranges::sort(plan.edits, [](const RenameEdit& lhs, const RenameEdit& rhs) {
            return std::tie(lhs.site.path, lhs.site.range.begin) <
                   std::tie(rhs.site.path, rhs.site.range.begin);
        });
        ranges::sort(plan.unconfirmed, [](const RenameNote& lhs, const RenameNote& rhs) {
            return std::tie(lhs.site.path, lhs.site.range.begin) <
                   std::tie(rhs.site.path, rhs.site.range.begin);
        });
        for(auto& entry: stale) {
            plan.stale.push_back(entry.getKey().str());
        }
        ranges::sort(plan.stale);
        for(auto& entry: unindexed) {
            plan.unindexed.push_back(entry.getKey().str());
        }
        ranges::sort(plan.unindexed);
        return edited;
    }
};

/// Symbols bearing `new_name` once `batch` is done: those named so that no
/// rename of the batch renames, and those its renames name so.
std::vector<index::IndexQuery::Located>
    named_after_batch(const index::IndexQuery& query,
                      llvm::StringRef new_name,
                      const llvm::DenseSet<index::SymbolHash>& group,
                      const llvm::DenseSet<Fid>& edited,
                      const RenameBatch& batch) {
    std::vector<index::IndexQuery::Located> named;
    llvm::DenseSet<index::SymbolHash> listed;
    for(auto& hit: all_named(query, new_name)) {
        if(listed.insert(hit.symbol.hash).second && !batch.renamed.contains(hit.symbol.hash)) {
            named.push_back(std::move(hit));
        }
    }
    for(auto file: edited) {
        auto source = query.serving(file);
        if(!source) {
            continue;
        }
        source->shard->for_each_relation([&](index::SymbolHash hash, const index::Relation&) {
            if(!listed.insert(hash).second || batch.renamed.contains(hash)) {
                return true;
            }
            if(auto info = query.symbol_info(hash, file); info && info->name == new_name) {
                if(auto located = query.resolve(hash, file)) {
                    named.push_back(std::move(*located));
                }
            }
            return true;
        });
    }
    if(auto given = batch.named.find(new_name); given != batch.named.end()) {
        for(auto& hit: given->second) {
            if(!group.contains(hit.symbol.hash)) {
                named.push_back(hit);
            }
        }
    }
    return named;
}

/// The scope a name is looked up in: an unscoped enumerator's is its
/// enum's.
index::SymbolHash scope_of(const index::IndexQuery& query,
                           const index::SymbolInfo& symbol,
                           Fid anchor) {
    if(symbol.kind == SymbolKind::EnumMember &&
       index::has_flag(symbol.flags, index::SymbolFlags::Completable)) {
        if(auto owner = query.symbol_info(symbol.parent, anchor)) {
            return owner->parent;
        }
    }
    return symbol.parent;
}

/// A function's parameters and locals belong to the declaration whose
/// name precedes them most closely in their file: another declaration's
/// never meet the renamed symbol.
std::pair<Fid, std::optional<std::uint32_t>> declaration_of(const index::IndexQuery& query,
                                                            index::SymbolHash home,
                                                            const index::Site& site) {
    std::optional<std::uint32_t> nearest;
    for(auto kind: {RelationKind::Definition, RelationKind::Declaration}) {
        for(auto& declared: query.sites(home, site.file, kind)) {
            if(declared.file == site.file && declared.range.begin < site.range.begin &&
               (!nearest || declared.range.begin > *nearest)) {
                nearest = declared.range.begin;
            }
        }
    }
    return std::pair(site.file, nearest);
}

/// The classes above and below `root`: a member of one hides or is hidden
/// by the renamed member, where a sibling's never meets it.
llvm::DenseSet<index::SymbolHash> related_classes(const index::IndexQuery& query,
                                                  const index::IndexQuery::Located& root) {
    llvm::DenseSet<index::SymbolHash> hierarchy{root.symbol.hash};
    for(bool up: {true, false}) {
        std::vector<index::IndexQuery::Located> pending{root};
        while(!pending.empty()) {
            auto next = std::move(pending.back());
            pending.pop_back();
            auto types = type_hierarchy(query, next.symbol.hash, next.site.file, {});
            for(auto& type: up ? types.supertypes : types.subtypes) {
                if(hierarchy.insert(type.symbol.hash).second) {
                    pending.push_back(std::move(type));
                }
            }
        }
    }
    return hierarchy;
}

void check_collisions(const index::IndexQuery& query,
                      const RenameTarget& target,
                      const llvm::DenseSet<index::SymbolHash>& group,
                      const llvm::DenseSet<Fid>& edited,
                      const RenameBatch& batch,
                      RenamePlan& plan) {
    const auto& root = target.symbol.symbol;
    bool macro = root.kind == SymbolKind::Macro;
    llvm::StringRef old_name = plan.old_name;
    llvm::StringRef new_name = plan.new_name;

    auto named = named_after_batch(query, new_name, group, edited, batch);
    // A category is indexed after its class (`Shape(Extras)`): another of
    // the class's by the new name would be declared twice.
    if(llvm::StringRef indexed = root.name; indexed != old_name) {
        auto objc_class = indexed.split('(').first;
        for(auto& hit: all_named(query, std::format("{}({})", objc_class, new_name))) {
            if(!group.contains(hit.symbol.hash) && !batch.renamed.contains(hit.symbol.hash)) {
                plan.conflicts.push_back(std::format("`{}` has a category `{}` already ({})",
                                                     objc_class,
                                                     std::string_view(new_name),
                                                     where(hit.site)));
            }
        }
    }

    // Both languages reserve `__x` and `_X` everywhere, and `_x` at file
    // and global namespace scope.
    auto check_reserved = [&plan, new_name](bool global) {
        if(new_name.contains("__") ||
           (new_name.starts_with("_") &&
            (global || (new_name.size() > 1 && clang::isUppercase(new_name[1]))))) {
            plan.warnings.push_back(
                std::format("`{}` is reserved for the implementation", std::string_view(new_name)));
        }
    };

    if(macro) {
        check_reserved(true);
        // A macro has no scope: it replaces every name it is spelled as.
        for(auto& other: named) {
            if(group.contains(other.symbol.hash)) {
                continue;
            }
            plan.conflicts.push_back(
                other.symbol.kind == SymbolKind::Macro
                    ? std::format("`{}` is a macro already ({})",
                                  std::string_view(new_name),
                                  where(other.site))
                    : std::format("`{}` names `{}` ({}), which the macro would replace",
                                  std::string_view(new_name),
                                  query.qualified_name(other.symbol.hash, other.site.file),
                                  where(other.site)));
        }
        auto tested = query.sites(EntityTable::unresolved_macro(new_name),
                                  target.symbol.site.file,
                                  RelationKind::Reference);
        if(!tested.empty()) {
            plan.conflicts.push_back(
                std::format("a directive tests `{}` ({}), which the macro "
                            "would define",
                            std::string_view(new_name),
                            where(tested.front())));
        }
        return;
    }

    auto anchor = target.symbol.site.file;
    auto home = scope_of(query, root, anchor);

    llvm::DenseSet<index::SymbolHash> hierarchy;
    auto parent = query.symbol_info(home, anchor);
    if(parent && class_like(parent->kind)) {
        auto renamed = batch.renamed.find(home);
        if((renamed == batch.renamed.end() ? parent->name : renamed->second) == new_name) {
            plan.conflicts.push_back(std::format("`{}` names the class the member belongs to",
                                                 std::string_view(new_name)));
        }
        if(auto located = query.resolve(home, anchor)) {
            hierarchy = related_classes(query, *located);
        }
    }
    bool local = parent && function_like(parent->kind);
    std::pair<Fid, std::optional<std::uint32_t>> declaration;
    if(local) {
        declaration = declaration_of(query, home, target.symbol.site);
    }
    check_reserved(home == 0);

    for(auto& other: named) {
        auto& symbol = other.symbol;
        if(group.contains(symbol.hash)) {
            continue;
        }
        if(symbol.kind == SymbolKind::Macro) {
            plan.conflicts.push_back(
                std::format("`{}` is a macro ({}): it would expand in place of the new name",
                            std::string_view(new_name),
                            where(other.site)));
            continue;
        }
        auto other_home = scope_of(query, symbol, other.site.file);
        if(other_home == home) {
            if(local && declaration_of(query, home, other.site) != declaration) {
                continue;
            }
            if(function_like(symbol.kind) && function_like(root.kind)) {
                // Overloads of the old name renamed alike stay overloads.
                if(symbol.name == old_name) {
                    continue;
                }
                // LIMITATION: the index tells no overloads apart by their
                // parameters: a function renamed onto another with the same
                // parameters makes a redefinition, yet the rename only warns
                // of the clash instead of refusing.
                plan.warnings.push_back(
                    std::format("`{}` already names a function in the same scope ({}): the "
                                "renamed function overloads it, which fails to build in C or "
                                "when their parameters are the same",
                                std::string_view(new_name),
                                where(other.site)));
            } else if(local) {
                // LIMITATION: other locals clash only within one block, and
                // the index records no blocks: a local renamed to the name of
                // a parameter or another local in its scope, or a function to
                // a name a caller's local hides, is renamed and fails to build.
                if(symbol.kind == root.kind &&
                   (root.kind == SymbolKind::Parameter || root.kind == SymbolKind::Label)) {
                    plan.conflicts.push_back(
                        std::format("`{}` already names a {} of the same function ({})",
                                    std::string_view(new_name),
                                    root.kind == SymbolKind::Label ? "label" : "parameter",
                                    where(other.site)));
                }
            } else if(symbol.kind == SymbolKind::Namespace && root.kind == SymbolKind::Namespace) {
                plan.conflicts.push_back(std::format(
                    "a namespace `{}` already exists in the same scope ({}); merging namespaces "
                    "is not supported",
                    std::string_view(new_name),
                    where(other.site)));
            } else {
                plan.conflicts.push_back(
                    std::format("`{}` is already declared in the same scope ({})",
                                std::string_view(new_name),
                                where(other.site)));
            }
            continue;
        }
        if(class_like(root.kind) && group.contains(other_home)) {
            plan.conflicts.push_back(
                std::format("`{}` is a member of the renamed class ({}), which may not share its "
                            "name",
                            std::string_view(new_name),
                            where(other.site)));
            continue;
        }
        if(hierarchy.contains(other_home)) {
            plan.conflicts.push_back(
                std::format("`{}` is a member of {} ({}), which the renamed member would hide or "
                            "be hidden by",
                            std::string_view(new_name),
                            query.qualified_name(other_home, other.site.file),
                            where(other.site)));
        }
    }
}

/// The plan of a rename to `renamed_to`; without one, where the old name
/// is spelled alone (spelled_name).
RenamePlan plan_rename(const index::IndexQuery& serving,
                       FileTable& files,
                       const RenameTarget& target,
                       std::optional<llvm::StringRef> renamed_to,
                       const RenameScope& scope,
                       const RenameBatch& batch,
                       llvm::ArrayRef<Outdated> outdated) {
    const auto& root = target.symbol.symbol;
    bool macro = root.kind == SymbolKind::Macro;
    llvm::StringRef new_name = renamed_to.value_or(llvm::StringRef());
    RenamePlan plan{.old_name = written_name(root).str(), .new_name = new_name.str()};
    if(renamed_to) {
        if(new_name == plan.old_name) {
            return plan;
        }
        if(auto invalid = invalid_identifier(new_name)) {
            plan.conflicts.push_back(std::move(*invalid));
            return plan;
        }
        if(macro && new_name == "defined") {
            plan.conflicts.push_back("`defined` cannot name a macro");
            return plan;
        }
    }

    // A rename edits names as the text spells them: a macro's also where
    // the expansions of a body resolve one to it.
    auto query = macro ? serving : serving.written_only();
    llvm::DenseSet<index::SymbolHash> group;
    for(auto& member: target.group) {
        group.insert(member.symbol.hash);
    }

    Planner planner{
        .serving = serving,
        .query = query,
        .files = files,
        .scope = scope,
        .batch = batch,
        .group = group,
        .plan = plan,
    };
    planner.collect_edits(target, macro);
    auto edited = planner.finalize_edits(target, outdated);
    if(renamed_to) {
        check_collisions(query, target, group, edited, batch, plan);
    }
    return plan;
}

}  // namespace

RenamePlan plan_rename(const index::IndexQuery& query,
                       FileTable& files,
                       const RenameTarget& target,
                       llvm::StringRef new_name,
                       const RenameScope& scope,
                       const RenameBatch& batch) {
    llvm::StringSet<> names{written_name(target.symbol.symbol), new_name};
    return plan_rename(query,
                       files,
                       target,
                       new_name,
                       scope,
                       batch,
                       outdated_files(query, files, scope, names));
}

RenamePlan spelled_name(const index::IndexQuery& query,
                        FileTable& files,
                        const RenameTarget& target,
                        const RenameScope& scope) {
    llvm::StringSet<> names{written_name(target.symbol.symbol)};
    return plan_rename(query,
                       files,
                       target,
                       std::nullopt,
                       scope,
                       RenameBatch(),
                       outdated_files(query, files, scope, names));
}

std::optional<std::string> outside_refusal(const index::IndexQuery& query,
                                           FileTable& files,
                                           const RenameTarget& target,
                                           const RenameScope& scope) {
    // Which files a rename changes depends on its old name alone.
    auto plan = plan_rename(query, files, target, std::nullopt, scope, RenameBatch(), {});
    if(plan.outside.empty()) {
        return std::nullopt;
    }
    return refusal(
        RenamePlan{.old_name = std::move(plan.old_name), .outside = std::move(plan.outside)});
}

BatchPlan plan_renames(const index::IndexQuery& query,
                       FileTable& files,
                       llvm::ArrayRef<Renaming> renamings,
                       const RenameScope& scope) {
    // A renaming whose symbol an earlier one renames already is planned
    // as nothing: the earlier plan holds its edits.
    RenameBatch batch;
    std::vector<std::optional<std::string>> repeats(renamings.size());
    for(std::uint32_t i = 0; i < renamings.size(); i += 1) {
        auto& [target, new_name] = renamings[i];
        if(auto earlier = batch.renamed.find(target.symbol.symbol.hash);
           earlier != batch.renamed.end()) {
            repeats[i] = earlier->second;
            continue;
        }
        for(auto& member: target.group) {
            batch.renamed.try_emplace(member.symbol.hash, new_name);
            batch.named[new_name].push_back(member);
        }
    }

    llvm::StringSet<> names;
    for(auto& [target, new_name]: renamings) {
        names.insert(written_name(target.symbol.symbol));
        names.insert(new_name);
    }
    auto outdated = outdated_files(query, files, scope, names);

    BatchPlan result;
    for(std::uint32_t i = 0; i < renamings.size(); i += 1) {
        auto& [target, new_name] = renamings[i];
        auto old_name = written_name(target.symbol.symbol).str();
        if(auto& earlier = repeats[i]) {
            auto& plan =
                result.plans.emplace_back(RenamePlan{.old_name = old_name, .new_name = new_name});
            if(*earlier == new_name) {
                plan.warnings.push_back(std::format("`{}` is renamed to `{}` already",
                                                    target.symbol.symbol.display_name(),
                                                    new_name));
            } else {
                plan.conflicts.push_back(std::format("`{}` is renamed to `{}` as well",
                                                     target.symbol.symbol.display_name(),
                                                     *earlier));
            }
            continue;
        }
        result.plans.push_back(plan_rename(query, files, target, new_name, scope, batch, outdated));
    }

    std::map<std::pair<std::string, std::uint32_t>, BatchEdit> edits;
    for(std::uint32_t i = 0; i < result.plans.size(); i += 1) {
        for(auto& edit: result.plans[i].edits) {
            auto [it, inserted] = edits.try_emplace({edit.site.path, edit.site.range.begin},
                                                    BatchEdit{.edit = edit, .plan = i});
            if(inserted) {
                continue;
            }
            auto& earlier = result.plans[it->second.plan].new_name;
            if(earlier != result.plans[i].new_name) {
                result.conflicts.push_back(
                    std::format("the name at {} would become both `{}` and `{}`",
                                where(edit.site),
                                earlier,
                                result.plans[i].new_name));
            }
        }
    }
    for(auto& edit: views::values(edits)) {
        result.edits.push_back(std::move(edit));
    }
    return result;
}

std::optional<std::string> apply_renames(llvm::StringRef text, const BatchPlan& batch, Fid file) {
    std::string result;
    std::uint32_t copied = 0;
    for(auto& [edit, owner]: batch.edits) {
        if(edit.site.file != file) {
            continue;
        }
        auto& plan = batch.plans[owner];
        auto begin = edit.site.range.begin;
        auto end = begin + static_cast<std::uint32_t>(plan.old_name.size());
        if(spellings(text, begin, end, plan.old_name).empty()) {
            return std::nullopt;
        }
        result += text.slice(copied, begin);
        result += plan.new_name;
        copied = end;
    }
    result += text.substr(copied);
    return result;
}

std::string refusal(const RenamePlan& plan) {
    auto reasons = plan.conflicts;
    reasons.insert(reasons.end(), plan.outside.begin(), plan.outside.end());
    if(!plan.stale.empty()) {
        reasons.push_back(std::format("these files changed since they were indexed: {}",
                                      llvm::join(plan.stale, ", ")));
    }
    if(!plan.unindexed.empty()) {
        reasons.push_back(
            std::format("these files are not indexed yet: {}", llvm::join(plan.unindexed, ", ")));
    }
    return std::format("cannot rename `{}`: {}", plan.old_name, llvm::join(reasons, "; "));
}

/// `title` and up to a handful of `items`, one a line.
static void list_notice(std::string& notice,
                        std::string_view title,
                        llvm::ArrayRef<std::string> items) {
    constexpr std::size_t shown_items = 5;
    if(items.empty()) {
        return;
    }
    notice += std::format("{}{}:", notice.empty() ? "" : "\n", title);
    for(auto& item: items.take_front(shown_items)) {
        notice += std::format("\n  {}", item);
    }
    if(items.size() > shown_items) {
        notice += std::format("\n  and {} more", items.size() - shown_items);
    }
}

Renamed to_protocol(const RenamePlan& plan,
                    llvm::StringRef new_name,
                    llvm::function_ref<std::optional<int>(Fid)> version_of,
                    PositionEncoding encoding) {
    Renamed renamed;
    using DocumentChange = protocol::variant<protocol::TextDocumentEdit,
                                             protocol::CreateFile,
                                             protocol::RenameFile,
                                             protocol::DeleteFile>;
    std::vector<DocumentChange> changes;
    protocol::TextDocumentEdit* change = nullptr;
    for(auto& edit: plan.edits) {
        if(!change || change->text_document.uri != to_uri(edit.site.path)) {
            protocol::TextDocumentEdit next{
                .text_document = {.uri = to_uri(edit.site.path),
                                  .version = version_of(edit.site.file)},
            };
            change = &std::get<protocol::TextDocumentEdit>(changes.emplace_back(std::move(next)));
        }
        change->edits.emplace_back(protocol::TextEdit{
            .range = to_range(edit.site, encoding),
            .new_text = new_name.str(),
        });
    }
    renamed.edit.document_changes = std::move(changes);

    list_notice(renamed.notice, std::format("Renaming `{}`", plan.old_name), plan.warnings);
    std::vector<std::string> left;
    for(auto& note: plan.unconfirmed) {
        left.push_back(std::format("{}:{}: {} ({})",
                                   note.site.path,
                                   note.site.begin.line + 1,
                                   note.line,
                                   note.reason));
    }
    list_notice(renamed.notice, std::format("Spellings of `{}` left alone", plan.old_name), left);
    return renamed;
}

}  // namespace clice::feature
