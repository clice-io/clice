module clice;

import :command.file_kind;
import :compile.compilation;
import :feature.code_actions;
import :feature.code_actions.action;
import :feature.code_actions.change_signature;
import :feature.formatting;
import :feature.rename;
import :index.query;
import :index.query.site;
import :index.symbol;
import :semantic.selection;
import :semantic.symbol;
import :syntax.lexer;
import :syntax.source_text;
import :vfs.file_table;

namespace clice::feature::action {

namespace {

/// Stands for the parameter's name in a type spelled with one, which binds
/// the declarators around it as a name.
constexpr llvm::StringRef placeholder = "__clice_parameter";

/// The parameter spelled for `from`, under its own name; nullopt where
/// `from` cannot name its type.
std::optional<ParameterText> spelled_for(CompilationUnit& unit,
                                         const clang::ParmVarDecl* param,
                                         const clang::DeclContext* from) {
    auto& context = unit.context();
    auto* function = llvm::cast<clang::FunctionDecl>(param->getDeclContext());
    auto text =
        type_name(context, param->getOriginalType(), from, function->getLocation(), placeholder);
    if(!text) {
        return std::nullopt;
    }
    auto at = static_cast<std::uint32_t>(text->find(placeholder));
    auto name = param->getName();
    text->replace(at, placeholder.size(), name);
    if(name.empty() && at == text->size() && text->ends_with(' ')) {
        text->pop_back();
        at -= 1;
    }
    return ParameterText{
        .text = std::move(*text),
        .name = {at, at + static_cast<std::uint32_t>(name.size())},
    };
}

/// The parameter as the declaration writes it, its default argument left
/// out of `written`; nullopt where a macro writes any of it.
std::optional<WrittenParameter> written_parameter(CompilationUnit& unit,
                                                  const clang::ParmVarDecl* param) {
    auto content = unit.focus_file().content();
    auto range = editable_range(unit, param->getSourceRange());
    if(!range) {
        return std::nullopt;
    }
    WrittenParameter written{.range = *range};
    auto end = range->end;
    if(param->hasDefaultArg() && !param->hasInheritedDefaultArg()) {
        auto value = editable_range(unit, param->getDefaultArgRange());
        if(!value) {
            return std::nullopt;
        }
        written.default_argument = content.slice(value->begin, value->end).str();
        auto declarator = content.slice(range->begin, value->begin).rtrim();
        if(!declarator.consume_back("=")) {
            return std::nullopt;
        }
        end = range->begin + static_cast<std::uint32_t>(declarator.rtrim().size());
    }
    if(param->getLocation().isMacroID()) {
        return std::nullopt;
    }
    auto text = content.slice(range->begin, end);
    // An unnamed parameter's location is where its name would go.
    auto at = unit.focus_file().written_offset(param->getLocation()).value_or(end);
    at = std::clamp(at, range->begin, end) - range->begin;
    auto length = static_cast<std::uint32_t>(param->getName().size());
    written.written = {
        .text = text.str(),
        .name = {at, at + length},
    };
    return written;
}

}  // namespace

void change_signature(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    const auto* decl = ctx.node.get<clang::FunctionDecl>();
    if(!decl || decl->isImplicit() || !decl->getDeclName().isIdentifier() ||
       decl->hasCXXExplicitFunctionObjectParameter()) {
        return;
    }
    // A C function without a prototype takes any arguments, and a variadic
    // one passes the trailing ones to no parameter.
    const auto* prototype = decl->getType()->getAs<clang::FunctionProtoType>();
    auto loc = decl->getFunctionTypeLoc();
    if(!prototype || prototype->isVariadic() || !loc) {
        return;
    }
    const auto* body = decl->doesThisDeclarationHaveABody() ? decl->getBody() : nullptr;
    if(body && ranges::any_of(ctx.node.children, [&](const SelectionTree::Node* child) {
           return child->get<clang::Stmt>() == body;
       })) {
        return;
    }
    auto name = editable_range(unit, decl->getLocation());
    auto list = editable_range(unit, {loc.getLParenLoc(), loc.getRParenLoc()});
    if(!name || !list) {
        return;
    }

    // Written outside the scope it declares the function in — out of line,
    // as a friend —, the declaration may name what that scope does not see.
    bool in_scope = decl->getLexicalDeclContext() == decl->getDeclContext();
    // Edited, an override may override nothing until the others follow.
    bool overridable = llvm::isa<clang::CXXMethodDecl>(decl);
    SignatureRequest request{
        .function = decl->getName().str(),
        .name = name->begin,
        .list = {list->begin + 1, list->end - 1},
    };
    for(const auto* param: decl->parameters()) {
        if(param->isInvalidDecl() || param->isParameterPack()) {
            return;
        }
        auto written = written_parameter(unit, param);
        if(!written) {
            return;
        }
        if(in_scope) {
            written->declared = written->written;
        } else if(auto declared = spelled_for(unit, param, decl->getDeclContext())) {
            written->declared = std::move(*declared);
        } else {
            return;
        }
        if(overridable && !param->getOriginalType()->isDependentType()) {
            written->anywhere = spelled_for(unit, param, unit.context().getTranslationUnitDecl());
        }
        request.parameters.push_back(std::move(*written));
    }
    out.push_back(CodeAction{
        .title = std::format("Apply the new signature of '{}' everywhere", request.function),
        .kind = action_kind::change_signature,
        .index = std::move(request),
    });
}

}  // namespace clice::feature::action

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

    /// The identifiers standing in the list itself, outside every bracket
    /// nested in it.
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
        if(in_list && kind == clang::tok::identifier) {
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
        if(plan.blocked()) {
            refuse(refusal(plan));
        }
    }

    /// The 0-based line holding `offset` of the text the index read, as
    /// the user sees it: in the focus file, in its buffer.
    std::uint32_t line_of(Fid file, std::uint32_t offset);

    std::string where(Fid file, std::uint32_t offset);

    /// A use the change leaves alone, at `offset` of the text the index
    /// read.
    void note(const index::Site& site, std::uint32_t offset, llvm::StringRef reason);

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

    /// Where a range of the focus file's text the index read lies in its
    /// buffer; nullopt where the user changed the text since, or right
    /// against what they changed, where an edit could go on either side of
    /// their change.
    std::optional<LocalSourceRange> to_buffer(LocalSourceRange range) const {
        if(range.end < prefix) {
            return range;
        }
        if(range.begin <= indexed_size - suffix) {
            return std::nullopt;
        }
        auto shift = [&](std::uint32_t offset) {
            return static_cast<std::uint32_t>(offset + inputs.content.size() - indexed_size);
        };
        return LocalSourceRange{shift(range.begin), shift(range.end)};
    }

    bool match_parameters();

    /// The default argument of new parameter `j` for the function `symbol`.
    std::optional<std::string> new_default(index::SymbolHash symbol, std::size_t j);

    /// The default argument old parameter `i` of `symbol` has.
    std::optional<std::string> old_default(index::SymbolHash symbol, std::size_t i);

    void rewrite_list(Fid file, const List& list, llvm::ArrayRef<std::string> items);

    void rewrite_declaration(const Declaration& declaration);

    /// A parameter the change removes that `declaration` still uses cannot
    /// go.
    void refuse_removed_uses(const Declaration& declaration);

    /// The symbol of a parameter a declaration names.
    index::IndexQuery::Located parameter_symbol(Fid file, const OldParameter& parameter);

    /// Whether `macro`'s body passes a comma no parentheses hold.
    bool expands_comma(Fid file, index::SymbolHash macro);

    /// The uses of `parameter` in `declaration` follow its new name.
    void rename_uses(const Declaration& declaration,
                     const OldParameter& parameter,
                     llvm::StringRef name);

    void rewrite_call(const RenameEdit& use, std::uint32_t open);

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

    /// How the focus file's text the index read and its buffer agree: from
    /// their start, from their end.
    std::uint32_t prefix = 0;

    std::uint32_t suffix = 0;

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
        if(auto moved = to_buffer({offset, offset})) {
            return buffer_source.positions().position(moved->begin, PositionEncoding::UTF8)->line;
        }
    }
    return text_of(file)->source.positions().position(offset, PositionEncoding::UTF8)->line;
}

std::string Planner::where(Fid file, std::uint32_t offset) {
    return std::format("{}:{}", inputs.files.display(file), line_of(file, offset) + 1);
}

void Planner::note(const index::Site& site, std::uint32_t offset, llvm::StringRef reason) {
    auto file = site.file;
    auto moved = file == inputs.file ? to_buffer({offset, offset}) : std::nullopt;
    auto line = moved ? index::line_at(buffer_source.positions(), moved->begin)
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
    return edited == written_default ? old_default(symbol, i) : written_default;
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

index::IndexQuery::Located Planner::parameter_symbol(Fid file, const OldParameter& parameter) {
    auto named = query.resolve_at(*query.symbol_at(file, parameter.name->begin));
    return *ranges::find_if(named, [](const index::IndexQuery::Located& located) {
        return located.symbol.kind == SymbolKind::Parameter;
    });
}

void Planner::rename_uses(const Declaration& declaration,
                          const OldParameter& parameter,
                          llvm::StringRef name) {
    if(auto target = rename_target(query, parameter_symbol(declaration.site.file, parameter))) {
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
    bool writes_defaults = &declarations[defaulting.at(symbol)] == &declaration;

    std::vector<std::string> items;
    for(std::size_t j = 0; j < request.parameters.size(); j += 1) {
        auto& written = request.parameters[j];
        auto written_name = llvm::StringRef(written.written.text)
                                .slice(written.written.name.begin, written.written.name.end);
        auto spelled = own ? std::optional(written.declared) : written.anywhere;
        auto i = from[j];
        bool retyped = !i || shape_of(inputs.file, old[*i]) !=
                                 without_name(written.written.text, written.written.name);
        if(retyped && !spelled) {
            refuse(std::format("the type of `{}` cannot be spelled in the override at {}",
                               written_name,
                               where(file, declaration.site.range.begin)));
            return;
        }
        std::string item = spelled ? spelled->text : "";
        if(i) {
            auto& mine = declaration.parameters[*i];
            auto my_name = name_of(file, mine);
            // A new name reaches the declarations naming it as the edited one
            // did.
            auto edited_name = name_of(inputs.file, old[*i]);
            bool renamed = !edited_name.empty() && !written_name.empty() &&
                           my_name == edited_name && written_name != my_name;
            auto name = renamed ? written_name : my_name;
            if(retyped) {
                item = with_name(*spelled, name);
            } else {
                // Retyped nowhere: the declaration keeps its own text.
                item = renamed ? (text.slice(mine.declarator.begin, mine.name->begin) + name +
                                  text.slice(mine.name->end, mine.declarator.end))
                                     .str()
                               : text.slice(mine.declarator.begin, mine.declarator.end).str();
            }
            if(renamed) {
                rename_uses(declaration, mine, name);
            }
        }
        if(auto value = writes_defaults ? new_default(symbol, j) : std::nullopt) {
            item += " = " + *value;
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

bool Planner::expands_comma(Fid file, index::SymbolHash macro) {
    auto info = query.symbol_info(macro, file);
    if(!info || info->kind != SymbolKind::Macro) {
        return false;
    }
    // LIMITATION: a macro the command line defines (`-DPAIR=1,2`), or one
    // reaching a comma through another macro, is taken for one argument.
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
    // writes.
    for(auto name: arguments->names) {
        auto cursor = query.symbol_at(file, name.begin);
        if(!cursor) {
            continue;
        }
        for(auto symbol: cursor->symbols) {
            if(expands_comma(file, symbol)) {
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
    indexed_size = static_cast<std::uint32_t>(before.size());
    auto bound = static_cast<std::uint32_t>(std::min(before.size(), after.size()));
    while(prefix < bound && before[prefix] == after[prefix]) {
        prefix += 1;
    }
    while(suffix < bound - prefix &&
          before[before.size() - 1 - suffix] == after[after.size() - 1 - suffix]) {
        suffix += 1;
    }
    // The parameter list is where the buffer first differs from the text.
    if(prefix < request.list.begin || prefix > request.list.end) {
        return std::nullopt;
    }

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
    // writing them, else the first in a header, which the calls see, else
    // the first.
    llvm::DenseMap<index::SymbolHash, llvm::SmallVector<std::size_t, 2>> by_function;
    for(auto [index, declaration]: views::enumerate(declarations)) {
        by_function[declaration.symbol].push_back(static_cast<std::size_t>(index));
    }
    for(auto& [symbol, indices]: by_function) {
        auto writing = ranges::find_if(indices, [&](std::size_t index) {
            return declarations[index].defaults();
        });
        auto header = ranges::find_if(indices, [&](std::size_t index) {
            return is_header_path(inputs.files.resolve(declarations[index].site.file));
        });
        defaulting[symbol] = writing != indices.end()  ? *writing
                             : header != indices.end() ? *header
                                                       : indices.front();
    }

    for(auto& declaration: declarations) {
        refuse_removed_uses(declaration);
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
        }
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
