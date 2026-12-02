module clice;

import :command.file_kind;
import :feature.change_signature;
import :feature.formatting;
import :feature.rename;
import :index.query;
import :index.query.site;
import :index.symbol;
import :semantic.symbol;
import :syntax.lexer;
import :syntax.source_text;
import :vfs.file_table;

namespace clice::feature {

namespace {

/// Every file is read as the newest C++ reads it: the lists this reads
/// split alike in every dialect.
const clang::LangOptions& dialect() {
    return raw_dialect(clang::Language::CXX, clang::LangStandard::lang_cxx26);
}

/// What a `<` does where the token before it stands: open a template's
/// arguments, compare, or what the index cannot tell.
enum class Angle : std::uint8_t {
    Opens,
    Compares,
    Unknown,
};

/// A bracketed list read off a text: its items, each from the first
/// character past the separator and the spaces after it to the end of its
/// last token, so that a comment before an item moves with it.
struct List {
    std::uint32_t open = 0;
    std::uint32_t close = 0;
    std::vector<LocalSourceRange> items;

    /// The identifiers its items spell, in the brackets nested in them too.
    std::vector<LocalSourceRange> names;
};

/// The list opened by the `(` or `<` at `open` in `text`, a whole file's
/// text; nullopt when its brackets do not balance, a directive stands in
/// it, or the index cannot tell what a `<` in it does (`angle` answers it
/// for the identifier before it).
std::optional<List> read_list(llvm::StringRef text,
                              std::uint32_t open,
                              llvm::function_ref<Angle(std::uint32_t)> angle) {
    enum class Bracket : std::uint8_t { Paren, Square, Brace, Angle };
    auto rest = text.substr(open);
    Lexer lexer(rest, dialect());
    const auto& words = keywords(dialect());
    auto first = lexer.advance();
    if(first.kind != clang::tok::l_paren && first.kind != clang::tok::less) {
        return std::nullopt;
    }
    llvm::SmallVector<Bracket, 8> brackets{first.kind == clang::tok::less ? Bracket::Angle
                                                                          : Bracket::Paren};
    List list{.open = open};
    std::uint32_t item_begin = first.range.end;
    std::optional<std::uint32_t> item_end;
    auto finish_item = [&] {
        if(!item_end) {
            return false;
        }
        auto begin = item_begin;
        while(begin < *item_end && clang::isWhitespace(rest[begin])) {
            begin += 1;
        }
        list.items.push_back({open + begin, open + *item_end});
        item_end.reset();
        return true;
    };
    Token previous;
    TokenKind previous_kind = clang::tok::unknown;
    TokenKind before_previous = clang::tok::unknown;
    while(true) {
        auto token = lexer.advance();
        if(token.is_eof() || token.is_directive_hash()) {
            return std::nullopt;
        }
        auto kind = token.is_identifier() ? keyword_kind(token.text(rest), words) : token.kind;
        bool in_list = brackets.size() == 1;
        bool closes = false;
        // Where the list's own `>` is, of a `>>` closing it and one inside.
        std::uint32_t closing = token.range.begin;
        switch(kind) {
            case clang::tok::l_paren: brackets.push_back(Bracket::Paren); break;
            case clang::tok::l_square: brackets.push_back(Bracket::Square); break;
            case clang::tok::l_brace: brackets.push_back(Bracket::Brace); break;
            case clang::tok::r_paren:
            case clang::tok::r_square:
            case clang::tok::r_brace: {
                auto expected = kind == clang::tok::r_paren    ? Bracket::Paren
                                : kind == clang::tok::r_square ? Bracket::Square
                                                               : Bracket::Brace;
                if(brackets.back() != expected) {
                    return std::nullopt;
                }
                brackets.pop_back();
                closes = brackets.empty();
                break;
            }
            case clang::tok::less: {
                // A `<` nested in another bracket opens nothing a comma of
                // the list stands in.
                if(!in_list && brackets.back() != Bracket::Angle) {
                    break;
                }
                auto opens = Angle::Compares;
                if(previous_kind == clang::tok::identifier) {
                    opens = before_previous == clang::tok::kw_template
                                ? Angle::Opens
                                : angle(open + previous.range.begin);
                } else if(previous_kind == clang::tok::kw_static_cast ||
                          previous_kind == clang::tok::kw_dynamic_cast ||
                          previous_kind == clang::tok::kw_const_cast ||
                          previous_kind == clang::tok::kw_reinterpret_cast) {
                    opens = Angle::Opens;
                } else if(previous_kind == clang::tok::r_square) {
                    // A lambda's template parameters, or a subscript compared.
                    opens = Angle::Unknown;
                }
                if(opens == Angle::Unknown) {
                    return std::nullopt;
                }
                if(opens == Angle::Opens) {
                    brackets.push_back(Bracket::Angle);
                }
                break;
            }
            case clang::tok::greater:
            case clang::tok::greatergreater: {
                if(brackets.back() != Bracket::Angle) {
                    break;
                }
                brackets.pop_back();
                if(kind == clang::tok::greatergreater) {
                    if(brackets.empty() || brackets.back() != Bracket::Angle) {
                        return std::nullopt;
                    }
                    brackets.pop_back();
                    closing += 1;
                }
                closes = brackets.empty();
                break;
            }
            case clang::tok::greaterequal:
            case clang::tok::greatergreaterequal: {
                if(brackets.back() == Bracket::Angle) {
                    return std::nullopt;
                }
                break;
            }
            case clang::tok::comma: {
                if(in_list) {
                    if(!finish_item()) {
                        return std::nullopt;
                    }
                    item_begin = token.range.end;
                    before_previous = previous_kind;
                    previous = token;
                    previous_kind = kind;
                    continue;
                }
                break;
            }
            default: break;
        }
        if(closes) {
            if(!finish_item() && !list.items.empty()) {
                return std::nullopt;
            }
            list.close = open + closing;
            return list;
        }
        if(kind == clang::tok::identifier) {
            list.names.push_back({open + token.range.begin, open + token.range.end});
        }
        item_end = token.range.end;
        before_previous = previous_kind;
        previous = token;
        previous_kind = kind;
    }
}

/// Visit the tokens of `text`, a whole file's text, from `begin` on, with
/// their kinds, until `visit` returns false.
void for_each_token(llvm::StringRef text,
                    std::uint32_t begin,
                    llvm::function_ref<bool(const Token&, TokenKind)> visit) {
    auto rest = text.substr(begin);
    Lexer lexer(rest, dialect());
    const auto& words = keywords(dialect());
    for(auto token = lexer.advance(); !token.is_eof(); token = lexer.advance()) {
        auto kind = token.is_identifier() ? keyword_kind(token.text(rest), words) : token.kind;
        token.range = {begin + token.range.begin, begin + token.range.end};
        if(!visit(token, kind)) {
            return;
        }
    }
}

/// The tokens of `range` in `text`, a whole file's text, with their kinds.
std::vector<std::pair<Token, TokenKind>> tokens_of(llvm::StringRef text, LocalSourceRange range) {
    std::vector<std::pair<Token, TokenKind>> tokens;
    for_each_token(text, range.begin, [&](const Token& token, TokenKind kind) {
        if(token.range.begin >= range.end) {
            return false;
        }
        tokens.emplace_back(token, kind);
        return true;
    });
    return tokens;
}

/// The first token of `text` at or after `offset`, with its kind.
std::optional<std::pair<Token, TokenKind>> token_at(llvm::StringRef text, std::uint32_t offset) {
    std::optional<std::pair<Token, TokenKind>> first;
    for_each_token(text, offset, [&](const Token& token, TokenKind kind) {
        first.emplace(token, kind);
        return false;
    });
    return first;
}

/// Where a parameter's default argument begins: past the `=` standing
/// outside its brackets.
std::optional<std::uint32_t> default_of(llvm::StringRef text, LocalSourceRange item) {
    std::int32_t depth = 0;
    for(auto& [token, kind]: tokens_of(text, item)) {
        if(kind == clang::tok::l_paren || kind == clang::tok::l_square ||
           kind == clang::tok::l_brace) {
            depth += 1;
        } else if(kind == clang::tok::r_paren || kind == clang::tok::r_square ||
                  kind == clang::tok::r_brace) {
            depth -= 1;
        } else if(kind == clang::tok::equal && depth == 0) {
            return token.range.end;
        }
    }
    return std::nullopt;
}

/// Whether a literal ends in a suffix a literal operator reads (`1_km`,
/// `1s`, `"text"sv`), which names the operator.
bool user_literal(llvm::StringRef literal, TokenKind kind) {
    if(kind != clang::tok::numeric_constant) {
        return clang::tok::isLiteral(kind) && !literal.ends_with("\"") && !literal.ends_with("'");
    }
    // What a number's own digits, exponent and suffixes spell; `bf16` is the
    // one suffix with a `b`.
    auto lower = literal.lower();
    if(lower.starts_with("0x")) {
        return lower.find_first_not_of("0123456789abcdefpx.'+-ulz") != std::string::npos;
    }
    if(lower.starts_with("0b")) {
        return lower.find_first_not_of("01b'ulz") != std::string::npos;
    }
    if(auto at = lower.find("bf16"); at != std::string::npos) {
        lower.erase(at, 4);
    }
    return lower.find_first_not_of("0123456789.'+-eulzf") != std::string::npos;
}

/// Whether text written at one place means the same at another: it names
/// nothing, only literals the language reads, keywords and punctuation.
bool names_nothing(llvm::StringRef text) {
    std::string owned = text.str();
    return ranges::none_of(tokens_of(owned, {0, static_cast<std::uint32_t>(owned.size())}),
                           [&](const auto& token) {
                               auto& [lexed, kind] = token;
                               return kind == clang::tok::identifier ||
                                      user_literal(lexed.text(owned), kind);
                           });
}

/// The tokens of `text` one space apart, for telling whether a
/// parameter's text changed: spaces and comments do not count.
std::string normalized(llvm::StringRef text) {
    std::string owned = text.str();
    std::string out;
    for(auto& [token, kind]: tokens_of(owned, {0, static_cast<std::uint32_t>(owned.size())})) {
        out += out.empty() ? "" : " ";
        out += token.text(owned);
    }
    return out;
}

/// `text` without the name at `name`, and the spaces before it.
std::string without_name(llvm::StringRef text, LocalSourceRange name) {
    return normalized((text.take_front(name.begin).rtrim() + " " + text.substr(name.end)).str());
}

/// `text` with `name` at the name's place, a space before it after a
/// word or a declarator; unnamed with an empty `name`.
std::string with_name(const ParameterText& parameter, llvm::StringRef name) {
    llvm::StringRef text = parameter.text;
    auto before = text.take_front(parameter.name.begin);
    auto after = text.substr(parameter.name.end);
    if(name.empty()) {
        return (before.rtrim() + after).str();
    }
    auto bound = before.rtrim();
    bool spaced = !bound.empty() && !bound.ends_with("(") &&
                  !(bound.ends_with("*") && bound.drop_back().rtrim().ends_with("("));
    return (bound + (spaced ? " " : "") + name + after).str();
}

/// A stretch two texts share: where it starts in either, and its length.
struct Shared {
    std::uint32_t before = 0;
    std::uint32_t after = 0;
    std::uint32_t length = 0;
};

/// The stretches `before` and `after` share, in order: the lines a
/// shortest line diff keeps (Myers'), and what the two sides of each change
/// begin and end with.
std::vector<Shared> shared_text(llvm::StringRef before, llvm::StringRef after) {
    auto starts = [](llvm::StringRef text) {
        std::vector<std::uint32_t> lines;
        for(std::size_t at = 0; at < text.size();) {
            lines.push_back(static_cast<std::uint32_t>(at));
            auto end = text.find('\n', at);
            at = end == llvm::StringRef::npos ? text.size() : end + 1;
        }
        lines.push_back(static_cast<std::uint32_t>(text.size()));
        return lines;
    };
    auto old_lines = starts(before);
    auto new_lines = starts(after);
    auto n = static_cast<std::int64_t>(old_lines.size()) - 1;
    auto m = static_cast<std::int64_t>(new_lines.size()) - 1;
    auto same = [&](std::int64_t x, std::int64_t y) {
        return before.slice(old_lines[x], old_lines[x + 1]) ==
               after.slice(new_lines[y], new_lines[y + 1]);
    };

    // The furthest line of `before` each diagonal k = x - y reaches after d
    // changed lines, and a copy of it for every d to walk back through. A
    // buffer more lines apart from the text the index read than the copies
    // can afford is one change.
    constexpr std::int64_t most_changes = 1024;
    auto limit = std::min(n + m, most_changes);
    std::vector<std::int64_t> furthest(2 * limit + 3, 0);
    auto at = [&](std::int64_t k) -> std::int64_t& {
        return furthest[k + limit + 1];
    };
    std::vector<std::vector<std::int64_t>> trace;
    std::optional<std::int64_t> changes;
    for(std::int64_t d = 0; d <= limit && !changes; d += 1) {
        for(std::int64_t k = -d; k <= d; k += 2) {
            auto x = k == -d || (k != d && at(k - 1) < at(k + 1)) ? at(k + 1) : at(k - 1) + 1;
            auto y = x - k;
            while(x < n && y < m && same(x, y)) {
                x += 1;
                y += 1;
            }
            at(k) = x;
            if(x >= n && y >= m) {
                changes = d;
                break;
            }
        }
        trace.emplace_back(furthest.begin() + (limit + 1 - d), furthest.begin() + (limit + 2 + d));
    }

    std::vector<std::pair<std::int64_t, std::int64_t>> kept;
    if(changes) {
        auto x = n;
        auto y = m;
        for(auto d = *changes; d > 0; d -= 1) {
            auto& previous = trace[d - 1];
            auto reached = [&](std::int64_t k) {
                return previous[k + d - 1];
            };
            auto k = x - y;
            bool inserted = k == -d || (k != d && reached(k - 1) < reached(k + 1));
            auto from = inserted ? k + 1 : k - 1;
            auto from_x = reached(from);
            for(auto step_x = inserted ? from_x : from_x + 1; x > step_x; x -= 1, y -= 1) {
                kept.emplace_back(x - 1, y - 1);
            }
            x = from_x;
            y = from_x - from;
        }
        for(; x > 0; x -= 1, y -= 1) {
            kept.emplace_back(x - 1, y - 1);
        }
        ranges::reverse(kept);
    }

    std::vector<Shared> shared;
    auto add = [&](std::uint32_t old_begin, std::uint32_t new_begin, std::uint32_t length) {
        if(length == 0) {
            return;
        }
        if(!shared.empty() && shared.back().before + shared.back().length == old_begin &&
           shared.back().after + shared.back().length == new_begin) {
            shared.back().length += length;
            return;
        }
        shared.push_back({.before = old_begin, .after = new_begin, .length = length});
    };
    std::int64_t x = 0;
    std::int64_t y = 0;
    auto change = [&](std::int64_t old_end, std::int64_t new_end) {
        auto old_text = before.slice(old_lines[x], old_lines[old_end]);
        auto new_text = after.slice(new_lines[y], new_lines[new_end]);
        auto bound = std::min(old_text.size(), new_text.size());
        std::size_t prefix = 0;
        while(prefix < bound && old_text[prefix] == new_text[prefix]) {
            prefix += 1;
        }
        std::size_t suffix = 0;
        while(suffix < bound - prefix &&
              old_text[old_text.size() - 1 - suffix] == new_text[new_text.size() - 1 - suffix]) {
            suffix += 1;
        }
        // Neither ends within a name or a number the change goes on with.
        auto continues = [](llvm::StringRef text, std::size_t at) {
            return at < text.size() &&
                   (is_identifier_char(text[at]) || text[at] == '.' || text[at] == '\'');
        };
        while(prefix > 0 && is_identifier_char(old_text[prefix - 1]) &&
              (continues(old_text, prefix) || continues(new_text, prefix))) {
            prefix -= 1;
        }
        while(suffix > 0 && is_identifier_char(old_text[old_text.size() - suffix]) &&
              (continues(old_text, old_text.size() - suffix - 1) ||
               continues(new_text, new_text.size() - suffix - 1))) {
            suffix -= 1;
        }
        add(old_lines[x], new_lines[y], static_cast<std::uint32_t>(prefix));
        add(old_lines[old_end] - static_cast<std::uint32_t>(suffix),
            new_lines[new_end] - static_cast<std::uint32_t>(suffix),
            static_cast<std::uint32_t>(suffix));
    };
    for(auto [old_line, new_line]: kept) {
        if(old_line != x || new_line != y) {
            change(old_line, new_line);
        }
        add(old_lines[old_line],
            new_lines[new_line],
            old_lines[old_line + 1] - old_lines[old_line]);
        x = old_line + 1;
        y = new_line + 1;
    }
    if(x != n || y != m) {
        change(n, m);
    }
    return shared;
}

/// A parameter as a declaration the index holds writes it.
struct OldParameter {
    LocalSourceRange item;

    /// The item without its default argument.
    LocalSourceRange declarator;

    /// The name's token; empty for an unnamed parameter.
    std::optional<LocalSourceRange> name;

    /// The default argument; empty for none.
    std::optional<LocalSourceRange> value;
};

/// One declaration of a function of the change, as its file's index read it.
struct Declaration {
    index::Site site;
    index::SymbolHash symbol = 0;
    List list;
    std::vector<OldParameter> parameters;

    /// It is a definition, whose body the parameters' names reach.
    bool defines = false;

    /// It is the declaration the user edited.
    bool edited = false;

    /// It writes default arguments.
    bool defaults() const {
        return ranges::any_of(parameters,
                              [](const OldParameter& each) { return each.value.has_value(); });
    }
};

/// The text of a file as its index read it, with its positions.
struct Text {
    std::string text;
    SourceText source;

    explicit Text(std::string content) : text(std::move(content)), source(text, dialect()) {}
};

class Planner {
public:
    Planner(const SignatureRequest& request, const SignatureInputs& inputs) :
        request(request), inputs(inputs), query(inputs.query.written_only()),
        buffer_source(inputs.content, dialect()) {}

    std::optional<SignatureChange> run();

private:
    Text* text_of(Fid file);

    void refuse(std::string reason) {
        if(!ranges::contains(refusals, reason)) {
            refusals.push_back(std::move(reason));
        }
    }

    /// What keeps a rename the change makes from being made.
    void refuse_blocked(const RenamePlan& plan) {
        for(auto& reason: plan.conflicts) {
            refuse(reason);
        }
        for(auto& reason: plan.outside) {
            refuse(reason);
        }
        if(!plan.stale.empty()) {
            refuse(std::format("these files changed since they were indexed: {}",
                               llvm::join(plan.stale, ", ")));
        }
        if(!plan.unindexed.empty()) {
            refuse(std::format("these files are not indexed yet: {}",
                               llvm::join(plan.unindexed, ", ")));
        }
    }

    /// The 0-based line holding `offset` of the text the index read, as
    /// the user sees it: in the focus file, in its buffer.
    std::uint32_t line_of(Fid file, std::uint32_t offset);

    std::string where(Fid file, std::uint32_t offset);

    /// A use the change leaves alone, at `offset` of the text the index
    /// read.
    void note(const index::Site& site, std::uint32_t offset, llvm::StringRef reason);

    /// The tokens before `name` of `file` in the declaration or statement
    /// naming it: from past the `;`, `{` or `}` before it.
    std::vector<std::pair<Token, TokenKind>> leading(Fid file, std::uint32_t name) {
        llvm::StringRef text = text_of(file)->text;
        auto start = text.find_last_of(";{}", name);
        start = start == llvm::StringRef::npos ? 0 : start + 1;
        return tokens_of(text, {static_cast<std::uint32_t>(start), name});
    }

    /// Whether the declaration naming the function at `name` declares a
    /// friend.
    bool befriends(Fid file, std::uint32_t name) {
        return ranges::any_of(leading(file, name), [](const auto& token) {
            return token.second == clang::tok::kw_friend;
        });
    }

    /// Whether the name at `name` is of an explicit instantiation: a
    /// `template` no `<` follows, nor names a member template.
    bool instantiates(Fid file, std::uint32_t name) {
        auto tokens = leading(file, name);
        for(std::size_t i = 0; i < tokens.size(); i += 1) {
            if(tokens[i].second != clang::tok::kw_template) {
                continue;
            }
            bool opens = i + 1 < tokens.size() && tokens[i + 1].second == clang::tok::less;
            bool member = i > 0 && (tokens[i - 1].second == clang::tok::coloncolon ||
                                    tokens[i - 1].second == clang::tok::period ||
                                    tokens[i - 1].second == clang::tok::arrow);
            if(!opens && !member) {
                return true;
            }
        }
        return false;
    }

    /// What a `<` after the identifier at `offset` of `file` does.
    Angle angle(Fid file, std::uint32_t offset);

    std::optional<List> list_at(Fid file, std::uint32_t open) {
        return read_list(text_of(file)->text, open, [&](std::uint32_t offset) {
            return angle(file, offset);
        });
    }

    /// The offset of the token after the name the site spells, past the
    /// template arguments written after it.
    std::optional<std::uint32_t> after_name(Fid file, const index::Site& site);

    /// The parameters of a list declaring `function`.
    std::vector<OldParameter> parameters_of(Fid file, const List& list, index::SymbolHash function);

    llvm::StringRef name_of(Fid file, const OldParameter& parameter);

    /// The parameter's text without its name, as normalized compares it.
    std::string shape_of(Fid file, const OldParameter& parameter);

    /// The stretch of the focus file holding `offset` of the text the index
    /// read, its edges included.
    const Shared* stretch_at(std::uint32_t offset) const {
        auto next = ranges::upper_bound(shared, offset, {}, &Shared::before);
        if(next == shared.begin()) {
            return nullptr;
        }
        auto& stretch = *std::prev(next);
        return offset <= stretch.before + stretch.length ? &stretch : nullptr;
    }

    /// The buffer offset of the focus file's `offset` in the text the index
    /// read; nullopt inside what the user changed since.
    std::optional<std::uint32_t> buffer_offset(std::uint32_t offset) const {
        auto* stretch = stretch_at(offset);
        return stretch ? std::optional(offset - stretch->before + stretch->after) : std::nullopt;
    }

    /// Where a range of the focus file's text the index read lies in its
    /// buffer, to be edited there: within one stretch the two share, and off
    /// its edges where the user changed the text — what they wrote against
    /// the range (a sign before a number, a term after it) may be part of
    /// it.
    std::optional<LocalSourceRange> to_buffer(LocalSourceRange range) const {
        auto* stretch = stretch_at(range.begin);
        if(!stretch) {
            return std::nullopt;
        }
        auto end = stretch->before + stretch->length;
        bool opens = stretch->before == 0 && stretch->after == 0;
        bool closes =
            end == indexed_size && stretch->after + stretch->length == inputs.content.size();
        if(range.end > end || (range.begin == stretch->before && !opens) ||
           (range.end == end && !closes)) {
            return std::nullopt;
        }
        return LocalSourceRange{range.begin - stretch->before + stretch->after,
                                range.end - stretch->before + stretch->after};
    }

    bool match_parameters();

    /// The default argument of new parameter `j` for the function `symbol`.
    std::optional<std::string> new_default(index::SymbolHash symbol, std::size_t j);

    /// The default argument old parameter `i` of `symbol` has.
    std::optional<std::string> old_default(index::SymbolHash symbol, std::size_t i);

    void rewrite_list(Fid file, const List& list, llvm::ArrayRef<std::string> items);

    void rewrite_declaration(const Declaration& declaration);

    /// A parameter the change removes that `declaration` still uses — a
    /// definition's body, a trailing return type, a macro's expansion
    /// among them — cannot go.
    void refuse_removed_uses(const Declaration& declaration);

    /// The symbol of a parameter a declaration names.
    index::IndexQuery::Located parameter_symbol(Fid file, const OldParameter& parameter);

    /// Whether `macro`, or a macro its body expands, passes a comma no
    /// parentheses hold.
    bool expands_comma(Fid file, index::SymbolHash macro, llvm::DenseSet<index::SymbolHash>& seen);

    /// Whether `macro`'s body, or that of a macro it expands, spells `name`.
    bool macro_spells(Fid file,
                      index::SymbolHash macro,
                      llvm::StringRef name,
                      llvm::DenseSet<index::SymbolHash>& seen);

    /// The uses of `parameter` in `declaration` — a definition's body, a
    /// trailing return type — follow its new name.
    void rename_uses(const Declaration& declaration,
                     const OldParameter& parameter,
                     llvm::StringRef name);

    void rewrite_call(const RenameEdit& use, std::uint32_t open);

    /// Whether the body of the definition `declaration` names `name`.
    bool body_names(const Declaration& declaration, llvm::StringRef name);

    void add_edit(Fid file, LocalSourceRange range, std::string text) {
        edits[file].push_back({range, std::move(text)});
    }

    SignatureChange finish();

private:
    const SignatureRequest& request;

    const SignatureInputs& inputs;

    index::IndexQuery query;

    SourceText buffer_source;

    llvm::DenseMap<Fid, std::unique_ptr<Text>> texts;

    /// What the focus file's text the index read and its buffer share.
    std::vector<Shared> shared;

    std::uint32_t indexed_size = 0;

    index::SymbolHash function = 0;

    /// The edited declaration's old parameters, in the text the index read.
    std::vector<OldParameter> old;

    /// The old parameter each new one is, if any.
    std::vector<std::optional<std::size_t>> from;

    /// Sorted by file, then offset.
    std::vector<Declaration> declarations;

    /// The declaration of each function writing its default arguments.
    llvm::DenseMap<index::SymbolHash, std::size_t> defaulting;

    std::map<Fid, std::vector<TextReplacement>> edits;

    /// The edits of the focus file in its buffer, the edited declaration's.
    std::vector<TextReplacement> buffer_edits;

    /// The edits renaming the uses of the edited definition's parameters,
    /// in the text the index read: where the user changed the text since,
    /// they renamed them already.
    std::vector<TextReplacement> edited_uses;

    std::vector<std::string> refusals;

    /// What the change leaves alone, by path and line.
    std::vector<std::tuple<std::string, std::uint32_t, std::string>> notes;

    std::vector<Renaming> renamings;

    /// Which renamings rename the edited definition's parameters.
    std::vector<bool> renames_edited;

    bool units_pending = false;
};

Text* Planner::text_of(Fid file) {
    auto& slot = texts[file];
    if(!slot) {
        auto text = query.serving_text(file);
        if(!text) {
            return nullptr;
        }
        slot = std::make_unique<Text>(std::move(*text));
    }
    return slot.get();
}

std::uint32_t Planner::line_of(Fid file, std::uint32_t offset) {
    if(file == inputs.file) {
        if(auto moved = buffer_offset(offset)) {
            return buffer_source.positions().position(*moved, PositionEncoding::UTF8)->line;
        }
    }
    return text_of(file)->source.positions().position(offset, PositionEncoding::UTF8)->line;
}

std::string Planner::where(Fid file, std::uint32_t offset) {
    return std::format("{}:{}", inputs.files.display(file), line_of(file, offset) + 1);
}

void Planner::note(const index::Site& site, std::uint32_t offset, llvm::StringRef reason) {
    auto file = site.file;
    auto moved = file == inputs.file ? buffer_offset(offset) : std::nullopt;
    auto line = moved ? index::line_at(buffer_source.positions(), *moved)
                      : index::line_at(text_of(file)->source.positions(), offset);
    notes.emplace_back(site.path,
                       line_of(file, offset),
                       std::format("{} ({})", line.trim(), reason));
}

Angle Planner::angle(Fid file, std::uint32_t offset) {
    auto cursor = query.symbol_at(file, offset);
    if(!cursor) {
        return Angle::Unknown;
    }
    std::optional<Angle> found;
    for(auto symbol: cursor->symbols) {
        auto info = query.symbol_info(symbol, file);
        if(!info) {
            continue;
        }
        auto each = Angle::Unknown;
        if(index::has_flag(info->flags, index::SymbolFlags::Template) ||
           index::has_flag(info->flags, index::SymbolFlags::Specialization) ||
           info->kind == SymbolKind::Concept || index::is_function(info->kind)) {
            // A function's name opens explicit template arguments.
            each = Angle::Opens;
        } else if(info->kind == SymbolKind::Variable || info->kind == SymbolKind::Field ||
                  info->kind == SymbolKind::Parameter || info->kind == SymbolKind::EnumMember) {
            each = Angle::Compares;
        }
        if(found && *found != each) {
            return Angle::Unknown;
        }
        found = each;
    }
    return found.value_or(Angle::Unknown);
}

std::optional<std::uint32_t> Planner::after_name(Fid file, const index::Site& site) {
    auto& text = text_of(file)->text;
    auto next = token_at(text, site.range.end);
    if(!next) {
        return std::nullopt;
    }
    if(next->second != clang::tok::less) {
        return next->first.range.begin;
    }
    auto arguments = list_at(file, next->first.range.begin);
    if(!arguments) {
        return std::nullopt;
    }
    auto after = token_at(text, arguments->close + 1);
    return after ? std::optional(after->first.range.begin) : std::nullopt;
}

std::vector<OldParameter> Planner::parameters_of(Fid file,
                                                 const List& list,
                                                 index::SymbolHash function) {
    auto& text = text_of(file)->text;
    std::vector<OldParameter> parameters;
    // `(void)` declares no parameter.
    if(list.items.size() == 1) {
        auto only = tokens_of(text, list.items.front());
        if(only.size() == 1 && only.front().second == clang::tok::kw_void) {
            return parameters;
        }
    }
    for(auto item: list.items) {
        OldParameter parameter{.item = item, .declarator = item};
        if(auto value = default_of(text, item)) {
            auto begin = *value;
            while(begin < item.end && clang::isWhitespace(text[begin])) {
                begin += 1;
            }
            parameter.value = LocalSourceRange{begin, item.end};
            auto end = *value - 1;
            while(end > item.begin && clang::isWhitespace(text[end - 1])) {
                end -= 1;
            }
            parameter.declarator.end = end;
        }
        // The name is the parameter the index has the function declare
        // there, a word C++ reserves included in C: those of a function
        // type spelled in its type are no parameters of the function.
        for(auto& [token, kind]: tokens_of(text, parameter.declarator)) {
            if(!token.is_identifier() || parameter.name) {
                continue;
            }
            auto cursor = query.symbol_at(file, token.range.begin);
            if(cursor && ranges::any_of(cursor->symbols, [&](index::SymbolHash symbol) {
                   auto info = query.symbol_info(symbol, file);
                   return info && info->kind == SymbolKind::Parameter && info->parent == function;
               })) {
                parameter.name = token.range;
            }
        }
        parameters.push_back(parameter);
    }
    return parameters;
}

llvm::StringRef Planner::name_of(Fid file, const OldParameter& parameter) {
    if(!parameter.name) {
        return {};
    }
    return llvm::StringRef(text_of(file)->text).slice(parameter.name->begin, parameter.name->end);
}

std::string Planner::shape_of(Fid file, const OldParameter& parameter) {
    auto declarator = llvm::StringRef(text_of(file)->text)
                          .slice(parameter.declarator.begin, parameter.declarator.end);
    if(!parameter.name) {
        return normalized(declarator);
    }
    auto begin = parameter.declarator.begin;
    return without_name(declarator, {parameter.name->begin - begin, parameter.name->end - begin});
}

bool Planner::match_parameters() {
    auto new_name = [&](std::size_t j) {
        auto& written = request.parameters[j].written;
        return llvm::StringRef(written.text).slice(written.name.begin, written.name.end);
    };
    auto new_shape = [&](std::size_t j) {
        auto& written = request.parameters[j].written;
        return without_name(written.text, written.name);
    };

    auto count = request.parameters.size();
    from.assign(count, std::nullopt);
    std::vector<bool> taken(old.size());
    // A parameter keeps its identity by its name.
    for(std::size_t j = 0; j < count; j += 1) {
        if(new_name(j).empty()) {
            continue;
        }
        for(std::size_t i = 0; i < old.size(); i += 1) {
            if(!taken[i] && name_of(inputs.file, old[i]) == new_name(j)) {
                from[j] = i;
                taken[i] = true;
                break;
            }
        }
    }
    // An unnamed one by its type, when no other unnamed one has it.
    auto unnamed = [&](std::size_t j) {
        return !from[j] && new_name(j).empty();
    };
    for(std::size_t j = 0; j < count; j += 1) {
        if(!unnamed(j)) {
            continue;
        }
        std::vector<std::size_t> alike;
        for(std::size_t i = 0; i < old.size(); i += 1) {
            if(!taken[i] && !old[i].name && shape_of(inputs.file, old[i]) == new_shape(j)) {
                alike.push_back(i);
            }
        }
        auto rivals = ranges::count_if(views::iota(std::size_t(0), count), [&](std::size_t other) {
            return unnamed(other) && new_shape(other) == new_shape(j);
        });
        if(alike.size() > 1 || rivals > 1) {
            refuse(std::format(
                "the parameters of type `{}` are told apart by their names alone: name them",
                new_shape(j)));
            return false;
        }
        if(alike.size() == 1) {
            from[j] = alike.front();
            taken[alike.front()] = true;
        }
    }
    // One whose name changed keeps its identity by its place.
    for(std::size_t j = 0; j < count && j < old.size(); j += 1) {
        if(!from[j] && !taken[j]) {
            from[j] = j;
            taken[j] = true;
        }
    }
    return true;
}

std::optional<std::string> Planner::old_default(index::SymbolHash symbol, std::size_t i) {
    auto found = defaulting.find(symbol);
    if(found == defaulting.end()) {
        return std::nullopt;
    }
    auto& declaration = declarations[found->second];
    auto& value = declaration.parameters[i].value;
    if(!value) {
        return std::nullopt;
    }
    return llvm::StringRef(text_of(declaration.site.file)->text)
        .slice(value->begin, value->end)
        .str();
}

std::optional<std::string> Planner::new_default(index::SymbolHash symbol, std::size_t j) {
    auto& written = request.parameters[j].default_argument;
    auto written_default = written.empty() ? std::nullopt : std::optional<std::string>(written);
    if(!from[j]) {
        return written_default;
    }
    auto i = *from[j];
    auto& value = old[i].value;
    auto edited =
        value
            ? std::optional(
                  llvm::StringRef(text_of(inputs.file)->text).slice(value->begin, value->end).str())
            : std::nullopt;
    // Unchanged where the user wrote it, a default stays as it is.
    if(edited == written_default) {
        return old_default(symbol, i);
    }
    // An override with a default of its own keeps it.
    if(symbol != function && old_default(symbol, i) != old_default(function, i)) {
        return old_default(symbol, i);
    }
    return written_default;
}

void Planner::rewrite_list(Fid file, const List& list, llvm::ArrayRef<std::string> items) {
    llvm::StringRef text = text_of(file)->text;
    auto& old_items = list.items;
    auto kept = std::min(old_items.size(), items.size());
    for(std::size_t i = 0; i < kept; i += 1) {
        auto range = old_items[i];
        if(text.slice(range.begin, range.end) != items[i]) {
            add_edit(file, range, items[i]);
        }
    }
    if(items.size() > old_items.size()) {
        auto added = llvm::join(items.drop_front(old_items.size()), ", ");
        if(old_items.empty()) {
            add_edit(file, {list.close, list.close}, added);
        } else {
            auto end = old_items.back().end;
            add_edit(file, {end, end}, ", " + added);
        }
    } else if(items.size() < old_items.size()) {
        auto begin = items.empty() ? list.open + 1 : old_items[items.size() - 1].end;
        auto end = items.empty() ? list.close : old_items.back().end;
        add_edit(file, {begin, end}, "");
    }
}

bool Planner::body_names(const Declaration& declaration, llvm::StringRef name) {
    auto file = declaration.site.file;
    auto& text = text_of(file)->text;
    auto end = static_cast<std::uint32_t>(text.size());
    for(auto& definition: query.definitions(declaration.symbol, file)) {
        if(definition.site.file == file && definition.site.range == declaration.site.range) {
            end = definition.extent.range.end;
        }
    }
    // From the first block outside parentheses to the definition's end: the
    // body, a function-try-block's handlers and what they catch, a
    // requires-expression's; a trailing return type's braces stand in its
    // `decltype(...)`.
    std::int32_t parens = 0;
    bool body = false;
    bool named = false;
    for_each_token(text, declaration.list.close + 1, [&](const Token& token, TokenKind kind) {
        if(token.range.begin >= end) {
            return false;
        }
        if(kind == clang::tok::l_paren) {
            parens += 1;
        } else if(kind == clang::tok::r_paren) {
            parens -= 1;
        } else if(parens == 0 && kind == clang::tok::l_brace) {
            body = true;
        } else if(body && kind == clang::tok::identifier) {
            named = token.text(text) == name;
            // A macro's expansion names what its body spells.
            if(auto cursor = named ? std::nullopt : query.symbol_at(file, token.range.begin)) {
                llvm::DenseSet<index::SymbolHash> seen;
                named = ranges::any_of(cursor->symbols, [&](index::SymbolHash symbol) {
                    return macro_spells(file, symbol, name, seen);
                });
            }
            return !named;
        }
        return true;
    });
    return named;
}

bool Planner::macro_spells(Fid file,
                           index::SymbolHash macro,
                           llvm::StringRef name,
                           llvm::DenseSet<index::SymbolHash>& seen) {
    auto info = query.symbol_info(macro, file);
    if(!info || info->kind != SymbolKind::Macro || !seen.insert(macro).second) {
        return false;
    }
    for(auto& definition: query.definitions(macro, file)) {
        auto defined = definition.extent.file;
        auto* source = text_of(defined);
        if(!source) {
            continue;
        }
        for(auto& [token, kind]:
            tokens_of(source->text, {definition.site.range.end, definition.extent.range.end})) {
            if(kind != clang::tok::identifier) {
                continue;
            }
            if(token.text(source->text) == name) {
                return true;
            }
            auto inner = inputs.query.symbol_at(defined, token.range.begin);
            if(inner && ranges::any_of(inner->symbols, [&](index::SymbolHash symbol) {
                   return macro_spells(defined, symbol, name, seen);
               })) {
                return true;
            }
        }
    }
    return false;
}

index::IndexQuery::Located Planner::parameter_symbol(Fid file, const OldParameter& parameter) {
    auto named = query.resolve_at(*query.symbol_at(file, parameter.name->begin));
    return *ranges::find_if(named, [](const index::IndexQuery::Located& located) {
        return located.symbol.kind == SymbolKind::Parameter;
    });
}

void Planner::rename_uses(const Declaration& declaration,
                          const OldParameter& parameter,
                          llvm::StringRef name) {
    auto file = declaration.site.file;
    if(declaration.defines && body_names(declaration, name)) {
        refuse(std::format("the definition at {} names `{}` already",
                           where(file, declaration.site.range.begin),
                           name));
        return;
    }
    if(auto target = rename_target(query, parameter_symbol(file, parameter))) {
        renamings.push_back({.target = std::move(*target), .new_name = name.str()});
        renames_edited.push_back(declaration.edited);
    }
}

void Planner::refuse_removed_uses(const Declaration& declaration) {
    auto file = declaration.site.file;
    for(auto [i, mine]: views::enumerate(declaration.parameters)) {
        if(!mine.name || ranges::contains(from, std::optional(static_cast<std::size_t>(i)))) {
            continue;
        }
        auto parameter = parameter_symbol(file, mine);
        auto uses = inputs.query.sites(parameter.symbol.hash, file, RelationKind::Reference);
        // Where the user changed the focus file, they took the use out, or
        // left it for the compiler to tell them.
        if(ranges::any_of(uses, [&](const index::Site& use) {
               return use.file != inputs.file || to_buffer(use.range).has_value();
           })) {
            refuse(std::format("the {} at {} uses `{}`, which the change removes",
                               declaration.defines ? "definition" : "declaration",
                               where(file, declaration.site.range.begin),
                               name_of(file, mine)));
        }
    }
}

void Planner::rewrite_declaration(const Declaration& declaration) {
    auto file = declaration.site.file;
    llvm::StringRef text = text_of(file)->text;
    auto symbol = declaration.symbol;
    bool own = symbol == function;
    auto at = where(file, declaration.site.range.begin);
    bool writes_defaults = &declarations[defaulting.at(symbol)] == &declaration;

    refuse_removed_uses(declaration);

    std::vector<std::string> items;
    llvm::StringSet<> names;
    auto named = [&](llvm::StringRef name) {
        if(!name.empty() && !names.insert(name).second) {
            refuse(std::format("the declaration at {} would name two parameters `{}`", at, name));
        }
    };
    for(std::size_t j = 0; j < request.parameters.size(); j += 1) {
        auto& written = request.parameters[j];
        auto written_name = llvm::StringRef(written.written.text)
                                .slice(written.written.name.begin, written.written.name.end);
        auto spelled = own ? std::optional(written.declared) : written.anywhere;
        std::string item;
        if(auto i = from[j]) {
            auto& mine = declaration.parameters[*i];
            auto my_name = name_of(file, mine);
            // A new name reaches the declarations naming it as the edited one
            // did.
            auto edited_name = name_of(inputs.file, old[*i]);
            bool renamed = !edited_name.empty() && !written_name.empty() &&
                           my_name == edited_name && written_name != my_name;
            auto name = renamed ? written_name : my_name;
            named(name);
            if(shape_of(inputs.file, old[*i]) ==
               without_name(written.written.text, written.written.name)) {
                // Retyped nowhere: the declaration keeps its own text.
                item = renamed ? (text.slice(mine.declarator.begin, mine.name->begin) + name +
                                  text.slice(mine.name->end, mine.declarator.end))
                                     .str()
                               : text.slice(mine.declarator.begin, mine.declarator.end).str();
            } else if(spelled) {
                item = with_name(*spelled, name);
            } else {
                refuse(std::format("the type of `{}` cannot be spelled in the override at {}",
                                   written_name,
                                   at));
                return;
            }
            if(renamed) {
                rename_uses(declaration, mine, name);
            }
        } else if(spelled) {
            item = spelled->text;
            named(written_name);
            if(declaration.defines && body_names(declaration, written_name)) {
                refuse(std::format("the definition at {} names `{}` already", at, written_name));
            }
        } else {
            refuse(std::format("the type of `{}` cannot be spelled in the override at {}",
                               written_name,
                               at));
            return;
        }
        if(writes_defaults) {
            if(auto value = new_default(symbol, j)) {
                // The user's default goes where they did not write it: what it
                // names may be another entity there, or none.
                auto mine = from[j] ? old_default(symbol, *from[j]) : std::nullopt;
                if(value != mine && !names_nothing(*value)) {
                    refuse(
                        std::format("`{}`, the default argument of `{}`, would go to the "
                                    "declaration at {}, which may not see what it names: "
                                    "write it there",
                                    *value,
                                    written_name,
                                    at));
                }
                item += " = " + *value;
            }
        }
        items.push_back(std::move(item));
    }
    // A C prototype taking nothing writes `void`, as the edited one does.
    if(items.empty() &&
       normalized(llvm::StringRef(inputs.content).slice(request.list.begin, request.list.end)) ==
           "void") {
        items.emplace_back("void");
    }
    if(declaration.parameters.empty() && !declaration.list.items.empty()) {
        // `(void)` gives way to the parameters.
        if(!items.empty()) {
            add_edit(file, declaration.list.items.front(), llvm::join(items, ", "));
        }
        return;
    }
    rewrite_list(file, declaration.list, items);
}

bool Planner::expands_comma(Fid file,
                            index::SymbolHash macro,
                            llvm::DenseSet<index::SymbolHash>& seen) {
    auto info = query.symbol_info(macro, file);
    if(!info || info->kind != SymbolKind::Macro || !seen.insert(macro).second) {
        return false;
    }
    // LIMITATION: a macro the command line defines (`-DPAIR=1,2`) is taken
    // for one argument: its value is in no file.
    for(auto& definition: query.definitions(macro, file)) {
        auto defined = definition.extent.file;
        auto* source = text_of(defined);
        if(!source) {
            continue;
        }
        // A function-like macro's parameters follow its name at once.
        auto parameters = source->text[definition.site.range.end] == '('
                              ? list_at(defined, definition.site.range.end)
                              : std::nullopt;
        auto body = parameters ? parameters->close + 1 : definition.site.range.end;
        std::int32_t depth = 0;
        for(auto& [token, kind]: tokens_of(source->text, {body, definition.extent.range.end})) {
            if(kind == clang::tok::l_paren || kind == clang::tok::l_square ||
               kind == clang::tok::l_brace) {
                depth += 1;
            } else if(kind == clang::tok::r_paren || kind == clang::tok::r_square ||
                      kind == clang::tok::r_brace) {
                depth -= 1;
            } else if(depth == 0 && kind == clang::tok::comma) {
                return true;
            } else if(depth == 0 && kind == clang::tok::identifier) {
                // What a variadic macro substitutes may hold commas.
                if(token.text(source->text) == "__VA_ARGS__" ||
                   token.text(source->text) == "__VA_OPT__") {
                    return true;
                }
                // What a body names, each expansion resolves.
                auto inner = inputs.query.symbol_at(defined, token.range.begin);
                if(inner && ranges::any_of(inner->symbols, [&](index::SymbolHash symbol) {
                       return expands_comma(defined, symbol, seen);
                   })) {
                    return true;
                }
            }
        }
    }
    return false;
}

void Planner::rewrite_call(const RenameEdit& use, std::uint32_t open) {
    auto file = use.site.file;
    auto at = where(file, use.site.range.begin);
    auto arguments = list_at(file, open);
    if(!arguments) {
        refuse(std::format("the arguments of the call at {} cannot be told apart", at));
        return;
    }
    llvm::StringRef text = text_of(file)->text;
    if(arguments->items.size() > old.size()) {
        refuse(std::format("the call at {} passes more arguments than `{}` takes",
                           at,
                           request.function));
        return;
    }
    if(ranges::any_of(arguments->items, [&](LocalSourceRange item) {
           return text.slice(item.begin, item.end).ends_with("...");
       })) {
        refuse(
            std::format("the call at {} expands a pack, whose arguments the change cannot "
                        "tell apart",
                        at));
        return;
    }
    // A macro expanding to a comma passes more arguments than its call
    // writes, the argument of a macro passing it on (`ID(PAIR)`) included.
    for(auto name: arguments->names) {
        auto cursor = query.symbol_at(file, name.begin);
        if(!cursor) {
            continue;
        }
        for(auto symbol: cursor->symbols) {
            llvm::DenseSet<index::SymbolHash> seen;
            if(expands_comma(file, symbol, seen)) {
                refuse(std::format("the call at {} passes arguments through the macro `{}`",
                                   at,
                                   text.slice(name.begin, name.end)));
                return;
            }
        }
    }

    // Each new parameter's argument: the one the call writes, else the
    // default it took; the defaults past the last written one are left out.
    auto symbol = use.symbol;
    auto passed = arguments->items.size();
    std::vector<std::optional<LocalSourceRange>> values;
    for(auto i: from) {
        values.push_back(i && *i < passed ? std::optional(arguments->items[*i]) : std::nullopt);
    }
    while(!values.empty() && !values.back() && new_default(symbol, values.size() - 1)) {
        values.pop_back();
    }
    // A call leaving parameters out takes their defaults where it sees them:
    // before it in its file, or in a header.
    if(values.size() < from.size()) {
        auto& defaults = declarations[defaulting.at(symbol)].site;
        bool seen = defaults.file == file ? defaults.range.begin < use.site.range.begin
                                          : is_header_path(inputs.files.resolve(defaults.file));
        if(!seen) {
            auto& parameter = request.parameters[values.size()].written;
            refuse(std::format(
                "the call at {} leaves `{}` out, whose default argument only the "
                "declaration at {} gives",
                at,
                llvm::StringRef(parameter.text).slice(parameter.name.begin, parameter.name.end),
                where(defaults.file, defaults.range.begin)));
            return;
        }
    }
    std::vector<std::string> items;
    for(auto [j, written]: views::enumerate(values)) {
        if(written) {
            items.push_back(text.slice(written->begin, written->end).str());
            continue;
        }
        auto& parameter = request.parameters[j].written;
        auto name = llvm::StringRef(parameter.text).slice(parameter.name.begin, parameter.name.end);
        auto value = new_default(symbol, j);
        if(!value && from[j]) {
            value = old_default(symbol, *from[j]);
        }
        if(!value) {
            refuse(
                std::format("the call at {} needs a value for `{}`: give it a default "
                            "argument, which the calls take",
                            at,
                            name));
            return;
        }
        if(!names_nothing(*value)) {
            refuse(
                std::format("the call at {} would pass `{}`, the default argument of `{}`, "
                            "which may name something else there",
                            at,
                            *value,
                            name));
            return;
        }
        items.push_back(std::move(*value));
    }
    rewrite_list(file, *arguments, items);
}

std::optional<SignatureChange> Planner::run() {
    auto* indexed = text_of(inputs.file);
    if(!indexed) {
        return std::nullopt;
    }
    llvm::StringRef before = indexed->text;
    llvm::StringRef after = inputs.content;
    if(before == after) {
        return std::nullopt;
    }
    // The parameter list is where the buffer first differs from the text.
    auto first = ranges::mismatch(before, after).in1 - before.begin();
    if(first < request.list.begin || first > request.list.end) {
        return std::nullopt;
    }
    shared = shared_text(before, after);
    indexed_size = static_cast<std::uint32_t>(before.size());

    auto cursor = query.symbol_at(inputs.file, request.name);
    if(!cursor) {
        return std::nullopt;
    }
    std::optional<index::IndexQuery::Located> declared;
    for(auto& located: query.resolve_at(*cursor)) {
        auto& symbol = located.symbol;
        auto range = cursor->site.range;
        if(index::is_function(symbol.kind) && symbol.name == request.function &&
           (query.relates_at(inputs.file, range, symbol.hash, RelationKind::Declaration) ||
            query.relates_at(inputs.file, range, symbol.hash, RelationKind::Definition))) {
            declared = located;
        }
    }
    if(!declared) {
        return std::nullopt;
    }
    function = declared->symbol.hash;
    auto old_list = list_at(inputs.file, request.list.begin - 1);
    if(!old_list) {
        return std::nullopt;
    }
    old = parameters_of(inputs.file, *old_list, function);
    if(!match_parameters()) {
        return finish();
    }
    // Nothing changed: the same parameters, in place, as they were.
    auto& text = indexed->text;
    if(old.size() == request.parameters.size() &&
       ranges::all_of(views::iota(std::size_t(0), old.size()), [&](std::size_t j) {
           auto range = old[j].item;
           auto& written = request.parameters[j];
           auto now = written.default_argument.empty()
                          ? written.written.text
                          : written.written.text + " = " + written.default_argument;
           return from[j] == j && normalized(llvm::StringRef(text).slice(range.begin, range.end)) ==
                                      normalized(now);
       })) {
        return std::nullopt;
    }

    auto target = rename_target(inputs.query, *declared);
    if(!target) {
        refuse(std::move(target.error()));
        return finish();
    }
    if(ranges::any_of(target->group, [](const index::IndexQuery::Located& member) {
           return index::has_flag(member.symbol.flags, index::SymbolFlags::Specialization);
       })) {
        refuse(
            std::format("`{}` has explicit specializations, whose parameters this does not "
                        "write",
                        request.function));
        return finish();
    }

    // The focus file is read as the index read it: its sites are mapped
    // into the buffer once planned.
    auto focus_path = inputs.files.resolve(inputs.file);
    auto read = [&](llvm::StringRef path) -> std::optional<std::string> {
        if(path == llvm::StringRef(focus_path)) {
            return text;
        }
        return inputs.scope.read(path);
    };
    units_pending = inputs.units_pending();
    RenameScope scope{
        .editable = inputs.scope.editable,
        .read = read,
        .units_pending = units_pending,
        .outside_folders = inputs.scope.outside_folders,
    };
    auto plan = spelled_name(inputs.query, inputs.files, *target, scope);
    refuse_blocked(plan);
    if(!refusals.empty()) {
        return finish();
    }
    for(auto& left: plan.unconfirmed) {
        note(left.site, left.site.range.begin, left.reason);
    }

    // A file that moved on since the plan read it has no text its offsets
    // fit.
    for(auto& edit: plan.edits) {
        if(!text_of(edit.site.file)) {
            refuse(std::format("these files changed since they were indexed: {}", edit.site.path));
            return finish();
        }
    }

    // The declarations, then the uses.
    std::vector<const RenameEdit*> uses;
    for(auto& edit: plan.edits) {
        if(!edit.kind.declares()) {
            uses.push_back(&edit);
            continue;
        }
        auto file = edit.site.file;
        auto open = after_name(file, edit.site);
        auto list = open ? list_at(file, *open) : std::nullopt;
        auto parameters =
            list ? parameters_of(file, *list, edit.symbol) : std::vector<OldParameter>();
        if(!list || parameters.size() != old.size()) {
            refuse(std::format("the parameters of the declaration at {} cannot be read",
                               where(file, edit.site.range.begin)));
            return finish();
        }
        declarations.push_back({
            .site = edit.site,
            .symbol = edit.symbol,
            .list = std::move(*list),
            .parameters = std::move(parameters),
            .defines = edit.kind.is_one_of(RelationKind::Definition),
            .edited = file == inputs.file && edit.site.range.begin == request.name,
        });
    }
    // Each function's default arguments live on one declaration: the one
    // writing them, else the first one the calls see: in a header, which
    // other files include, else the first in its file.
    llvm::DenseMap<index::SymbolHash, llvm::SmallVector<std::size_t, 2>> by_function;
    for(auto [index, declaration]: views::enumerate(declarations)) {
        by_function[declaration.symbol].push_back(static_cast<std::size_t>(index));
    }
    for(auto& [symbol, indices]: by_function) {
        auto writing =
            ranges::to<std::vector<std::size_t>>(indices | views::filter([&](std::size_t index) {
                                                     return declarations[index].defaults();
                                                 }));
        if(writing.size() > 1) {
            refuse(std::format("the default arguments of `{}` are written at {} and at {}",
                               request.function,
                               where(declarations[writing[0]].site.file,
                                     declarations[writing[0]].site.range.begin),
                               where(declarations[writing[1]].site.file,
                                     declarations[writing[1]].site.range.begin)));
            return finish();
        }
        if(!writing.empty()) {
            defaulting[symbol] = writing.front();
            continue;
        }
        // A friend declaration gives default arguments only as the one
        // declaration of the function.
        auto may_default = [&](std::size_t index) {
            auto& declaration = declarations[index];
            return indices.size() == 1 ||
                   !befriends(declaration.site.file, declaration.site.range.begin);
        };
        // LIMITATION: a source declaring the function itself and calling it
        // before it includes the header sees no default there.
        auto first = ranges::find_if(indices, [&](std::size_t index) {
            return may_default(index) &&
                   is_header_path(inputs.files.resolve(declarations[index].site.file));
        });
        if(first == indices.end()) {
            first = ranges::find_if(indices, may_default);
        }
        defaulting[symbol] = first != indices.end() ? *first : indices.front();
    }
    // A default argument never precedes a parameter without one.
    for(auto& [symbol, indices]: by_function) {
        bool defaulted = false;
        for(std::size_t j = 0; j < request.parameters.size(); j += 1) {
            auto has = new_default(symbol, j).has_value();
            if(defaulted && !has) {
                auto& parameter = request.parameters[j].written;
                refuse(
                    std::format("`{}` would follow a parameter with a default argument without one",
                                llvm::StringRef(parameter.text)
                                    .slice(parameter.name.begin, parameter.name.end)));
                return finish();
            }
            defaulted = defaulted || has;
        }
    }

    for(auto& declaration: declarations) {
        if(!declaration.edited) {
            rewrite_declaration(declaration);
            continue;
        }
        // The user's own declaration keeps what they wrote, but the default
        // arguments another declaration writes, which they go to.
        if(&declarations[defaulting.at(declaration.symbol)] != &declaration) {
            for(auto& parameter: request.parameters) {
                if(!parameter.default_argument.empty()) {
                    buffer_edits.push_back({parameter.range, parameter.written.text});
                }
            }
        }
        refuse_removed_uses(declaration);
        // Its uses of a parameter it renamed follow the name.
        for(auto [j, i]: views::enumerate(from)) {
            auto& written = request.parameters[j].written;
            auto name = llvm::StringRef(written.text).slice(written.name.begin, written.name.end);
            if(i && old[*i].name && !name.empty() && name_of(inputs.file, old[*i]) != name) {
                rename_uses(declaration, old[*i], name);
            }
        }
    }
    if(!refusals.empty()) {
        return finish();
    }

    for(auto* use: uses) {
        auto file = use->site.file;
        auto open = after_name(file, use->site);
        auto& source = text_of(file)->text;
        if(instantiates(file, use->site.range.begin)) {
            refuse(
                std::format("the explicit instantiation at {} names the parameters' types, "
                            "which the change does not write",
                            where(file, use->site.range.begin)));
            continue;
        }
        if(open && source[*open] == '(') {
            rewrite_call(*use, *open);
            continue;
        }
        // A using-declaration names it, and changes with it.
        auto line = index::line_at(text_of(file)->source.positions(), use->site.range.begin);
        auto line_begin = static_cast<std::uint32_t>(line.data() - source.data());
        auto leading = tokens_of(source, {line_begin, use->site.range.begin});
        if(!leading.empty() && leading.front().second == clang::tok::kw_using) {
            continue;
        }
        note(use->site,
             use->site.range.begin,
             "named here without a call, which the change leaves alone");
    }
    if(!refusals.empty()) {
        return finish();
    }

    if(!renamings.empty()) {
        auto batch = plan_renames(inputs.query, inputs.files, renamings, scope);
        for(auto& each: batch.plans) {
            refuse_blocked(each);
            for(auto& left: each.unconfirmed) {
                note(left.site, left.site.range.begin, left.reason);
            }
        }
        for(auto& reason: batch.conflicts) {
            refuse(reason);
        }
        if(!refusals.empty()) {
            return finish();
        }
        for(auto& [edit, owner]: batch.edits) {
            auto file = edit.site.file;
            auto offset = edit.site.range.begin;
            // The names in the lists are rewritten with the lists.
            if(ranges::any_of(declarations, [&](const Declaration& declaration) {
                   return declaration.site.file == file && offset > declaration.list.open &&
                          offset < declaration.list.close;
               })) {
                continue;
            }
            auto& name = batch.plans[owner].new_name;
            if(renames_edited[owner]) {
                edited_uses.push_back({edit.site.range, name});
            } else {
                add_edit(file, edit.site.range, name);
            }
        }
    }
    return finish();
}

SignatureChange Planner::finish() {
    SignatureChange change;
    if(!refusals.empty()) {
        change.refusal = std::format("cannot change the signature of `{}`: {}",
                                     request.function,
                                     llvm::join(refusals, "; "));
        return change;
    }
    std::map<std::string, std::pair<Fid, std::vector<TextReplacement>>> by_path;
    auto& focus = by_path[std::string(inputs.path)];
    focus.first = inputs.file;
    focus.second = std::move(buffer_edits);
    for(auto& replacement: edited_uses) {
        if(auto moved = to_buffer(replacement.range)) {
            focus.second.push_back({*moved, std::move(replacement.text)});
            continue;
        }
        notes.emplace_back(std::string(inputs.path),
                           line_of(inputs.file, replacement.range.begin),
                           std::format("a use of the parameter now named `{}`, in what the file "
                                       "changed since it was indexed, is left as it is",
                                       replacement.text));
    }
    for(auto& [file, replacements]: edits) {
        if(file != inputs.file) {
            by_path[inputs.files.display(file)] = {file, std::move(replacements)};
            continue;
        }
        // The focus file's edits move into its buffer.
        for(auto& replacement: replacements) {
            auto moved = to_buffer(replacement.range);
            if(!moved) {
                change.refusal = std::format(
                    "cannot change the signature of `{}`: the file changed at {} since it was "
                    "indexed",
                    request.function,
                    where(file, replacement.range.begin));
                return change;
            }
            focus.second.push_back({*moved, std::move(replacement.text)});
        }
    }
    for(auto& [path, entry]: by_path) {
        auto& [file, replacements] = entry;
        if(replacements.empty()) {
            continue;
        }
        bool in_focus = file == inputs.file;
        llvm::StringRef content = in_focus ? inputs.content : llvm::StringRef(text_of(file)->text);
        ranges::sort(replacements, {}, [](const TextReplacement& each) {
            return std::pair(each.range.begin, each.range.end);
        });
        // A call's arguments moving where a renamed parameter is spelled.
        for(std::size_t k = 1; k < replacements.size(); k += 1) {
            if(replacements[k].range.begin < replacements[k - 1].range.end) {
                change.refusal =
                    std::format("cannot change the signature of `{}`: its edits at {} overlap",
                                request.function,
                                path);
                return change;
            }
        }
        auto style = in_focus ? std::string(inputs.path) : std::string(inputs.files.resolve(file));
        auto formatted = format_edits(style, content, std::move(replacements));
        if(in_focus) {
            change.focus = std::move(formatted);
            continue;
        }
        SourceText source(content, dialect());
        for(auto& replacement: formatted) {
            auto site = index::site_of(file, path, source.positions(), replacement.range);
            assert(site && "a formatted edit stays in its text");
            change.others.push_back(
                {.site = std::move(*site), .text = std::move(replacement.text)});
        }
    }
    if(units_pending) {
        change.notice = "some units of the build are not indexed yet: their calls are not changed";
    }
    ranges::sort(notes);
    if(!notes.empty()) {
        change.notice += std::format("{}Uses of `{}` left alone:",
                                     change.notice.empty() ? "" : "\n",
                                     request.function);
        for(auto& [path, line, text]: notes) {
            change.notice += std::format("\n  {}:{}: {}", path, line + 1, text);
        }
    }
    return change;
}

}  // namespace

std::optional<SignatureChange> plan_signature_change(const SignatureRequest& request,
                                                     const SignatureInputs& inputs) {
    auto change = Planner(request, inputs).run();
    if(change && change->refusal.empty() && change->focus.empty() && change->others.empty() &&
       change->notice.empty()) {
        return std::nullopt;
    }
    return change;
}

}  // namespace clice::feature
