module clice;

import :compile.inactive_regions;
import :feature.semantic_tokens.stream;
import :feature.semantic_tokens;
import :index.query.entries;
import :index.query;
import :index.symbol;
import :index.indexing.tu_index;
import :semantic.token_class;
import :syntax.source_text;
import :syntax.token;

namespace clice::feature {

namespace {

using Kind = SemanticTokenKind;
using Modifier = SemanticTokenModifier;

struct Painter {
    llvm::DenseMap<std::uint32_t, clang::tok::TokenKind> lexed{};
    TokenFacts facts;
    llvm::DenseMap<std::uint32_t, TokenClass> owned{};

    explicit Painter(SourceText& source) {
        // The token kinds names_token reads.
        for(const auto& token: source.lexical().tokens) {
            lexed.try_emplace(token.range.begin, source.kind(token));
        }
    }

    bool anchors(std::uint32_t offset, const TokenClass& token) const {
        auto it = lexed.find(offset);
        return it != lexed.end() && names_token(it->second, token);
    }

    /// A name of several tokens its declaration owns whole (`~Widget`,
    /// `operator+`, a module name) paints every token of it the AST would,
    /// over the names nested in it; any other name its first token.
    void paint(LocalSourceRange range, const TokenClass& token) {
        // What a macro's expansion declares or names is spelled in its
        // definition: the expansion's name is the macro's alone.
        if(token.kind == Kind::Macro) {
            // FIXME: when variants resolve one invocation to different macros, the last
            // read wins: `empty`, `callable` and `controlFlow` follow the shards' order
            // instead of being combined like the other names.
            owned[range.begin] = token;
            return;
        }
        if(anchors(range.begin, token)) {
            combine(facts.semantic[range.begin], token);
        }
        if(token.has(Modifier::Destructor) || token.kind == Kind::Operator ||
           token.kind == Kind::Module) {
            for(auto offset = range.begin + 1; offset < range.end; offset += 1) {
                if(anchors(offset, token)) {
                    owned[offset] = token;
                }
            }
        }
    }
};

}  // namespace

auto semantic_tokens(SourceText& source,
                     const index::FileEntries& entries,
                     index::SymbolResolver resolve,
                     const SemanticTokensOptions& options) -> std::vector<SemanticToken> {
    auto content = source.text();
    Painter painter(source);
    llvm::DenseSet<std::pair<std::uint32_t, index::SymbolHash>> declared;

    // A declaration paints the name an occurrence of it writes: the
    // accessors an @synthesize defines lie at the property's name, which
    // names the property alone.
    llvm::DenseSet<std::pair<std::uint32_t, index::SymbolHash>> written;
    for(const auto& occurrence: entries.occurrences) {
        written.insert({occurrence.range.begin, occurrence.target});
    }
    for(const auto& decl: entries.decls) {
        if(!written.contains({decl.range.begin, decl.symbol})) {
            continue;
        }
        auto info = resolve(decl.symbol);
        if(!info || info->token_class.kind == Kind::None) {
            continue;
        }
        auto token = info->token_class;
        token.modifiers |= mask(decl.definition ? Modifier::Definition : Modifier::Declaration);
        painter.paint(decl.range, token);
        declared.insert({decl.range.begin, decl.symbol});
    }
    for(const auto& occurrence: entries.occurrences) {
        auto begin = occurrence.range.begin;
        if(declared.contains({begin, occurrence.target})) {
            continue;
        }
        auto info = resolve(occurrence.target);
        if(!info || info->token_class.kind == Kind::None) {
            continue;
        }
        // `override` and `final` lead to the methods they override without
        // spelling them.
        auto spelling = content.slice(begin, occurrence.range.end);
        if(is_override_keyword(spelling) && info->name != spelling) {
            continue;
        }
        painter.paint(occurrence.range, info->token_class);
    }
    for(auto& [offset, token]: painter.owned) {
        painter.facts.semantic[offset] = token;
    }
    for(const auto& write: entries.writes) {
        if(auto it = painter.facts.semantic.find(write.range.begin);
           it != painter.facts.semantic.end() && it->second.kind != Kind::Macro) {
            it->second.modifiers |= mask(Modifier::Modification);
        }
    }

    return semantic_token_stream(source, painter.facts, options);
}

auto semantic_tokens(SourceText& source,
                     const index::IndexQuery& query,
                     const index::IndexSource& index,
                     const SemanticTokensOptions& options,
                     llvm::ArrayRef<std::uint32_t> only_in) -> std::vector<SemanticToken> {
    auto entries = index::extract_entries(*index.shard);
    if(!only_in.empty()) {
        auto outside = [&](const auto& entry) {
            return !inactive_at(only_in, entry.range.begin);
        };
        std::erase_if(entries.decls, outside);
        std::erase_if(entries.occurrences, outside);
        std::erase_if(entries.writes, outside);
    }
    return semantic_tokens(
        source,
        entries,
        [&](index::SymbolHash hash) { return query.symbol_info(hash, index.file); },
        options);
}

auto merge(std::vector<SemanticToken> ast,
           llvm::ArrayRef<SemanticToken> index,
           llvm::ArrayRef<std::uint32_t> skipped) -> std::vector<SemanticToken> {
    auto inactive = mask(SemanticTokenModifier::Inactive);
    auto end_of = [](const SemanticToken& token) {
        return token.range.end;
    };
    // The AST merges the adjacent tokens of inactive code it classifies
    // alike (`f()` one plain token) and the index a name of several tokens
    // (`~Widget`): each splits the other's.
    std::vector<SemanticToken> merged;
    merged.reserve(ast.size());
    auto next = index.begin();
    for(const auto& token: ast) {
        if(!inactive_at(skipped, token.range.begin)) {
            merged.push_back(token);
            continue;
        }
        next = ranges::upper_bound(next, index.end(), token.range.begin, {}, end_of);
        auto at = token.range.begin;
        for(; next != index.end() && next->range.begin < token.range.end; ++next) {
            auto begin = std::max(next->range.begin, at);
            auto end = std::min(next->range.end, token.range.end);
            if(begin > at) {
                merged.push_back({
                    {at, begin},
                    token.kind,
                    token.modifiers
                });
            }
            merged.push_back({
                {begin, end},
                next->kind,
                next->modifiers | inactive
            });
            at = end;
            if(next->range.end > token.range.end) {
                break;
            }
        }
        if(at < token.range.end) {
            merged.push_back({
                {at, token.range.end},
                token.kind,
                token.modifiers
            });
        }
    }
    return merged;
}

void merge_preamble_macros(const index::TUIndex& preamble, std::vector<SemanticToken>& tokens) {
    llvm::DenseMap<std::uint32_t, std::uint32_t> modifiers;
    preamble.shard_of(preamble.focus_file())
        .for_each_occurrence([&](const index::Occurrence& occurrence) {
            auto symbol = preamble.find_symbol(occurrence.target);
            if(symbol && symbol->token_class.kind == SemanticTokenKind::Macro) {
                modifiers.try_emplace(occurrence.range.begin, symbol->token_class.modifiers);
            }
            return true;
        });
    for(auto& token: tokens) {
        if(token.kind != SemanticTokenKind::Macro) {
            continue;
        }
        if(auto it = modifiers.find(token.range.begin); it != modifiers.end()) {
            token.modifiers |= it->second;
        }
    }
}

}  // namespace clice::feature
