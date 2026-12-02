module clice;

import :compile.compilation;
import :feature.change_signature;
import :feature.code_actions;
import :feature.code_actions.action;
import :semantic.selection;
import :syntax.lexer;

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

/// The tokens of the focus file in `range`.
std::vector<Token> tokens_in(CompilationUnit& unit, LocalSourceRange range) {
    // The lexer reads on to the text's end, where its buffer ends.
    Lexer lexer(unit.focus_file().content().substr(range.begin), unit.lang_options());
    std::vector<Token> tokens;
    for(auto token = lexer.advance(); !token.is_eof() && token.range.begin < range.length();
        token = lexer.advance()) {
        token.range = {range.begin + token.range.begin, range.begin + token.range.end};
        tokens.push_back(token);
    }
    return tokens;
}

/// The items of `params` in the list `list` spans, its parentheses
/// included: each from its first token past the comma before it to its last
/// before the next. Clang's range of a parameter leaves out the attributes
/// before it and a qualifier after an unnamed one's type. Nullopt where a
/// macro writes a parameter.
std::optional<std::vector<LocalSourceRange>>
    parameter_items(CompilationUnit& unit,
                    LocalSourceRange list,
                    llvm::ArrayRef<clang::ParmVarDecl*> params) {
    std::vector<LocalSourceRange> written;
    for(const auto* param: params) {
        auto range = editable_range(unit, param->getSourceRange());
        if(!range) {
            return std::nullopt;
        }
        written.push_back(*range);
    }
    // Between two parameters, the first comma outside an attribute's
    // brackets parts them.
    std::vector<std::uint32_t> separators{list.begin};
    for(std::size_t i = 1; i < written.size(); i += 1) {
        std::int32_t depth = 0;
        auto gap = tokens_in(unit, {written[i - 1].end, written[i].begin});
        auto comma = ranges::find_if(gap, [&](const Token& token) {
            if(token.kind == clang::tok::l_square || token.kind == clang::tok::l_paren) {
                depth += 1;
            } else if(token.kind == clang::tok::r_square || token.kind == clang::tok::r_paren) {
                depth -= 1;
            }
            return depth == 0 && token.kind == clang::tok::comma;
        });
        if(comma == gap.end()) {
            return std::nullopt;
        }
        separators.push_back(comma->range.begin);
    }
    separators.push_back(list.end - 1);
    std::vector<LocalSourceRange> items;
    for(std::size_t i = 0; i < written.size(); i += 1) {
        auto tokens = tokens_in(unit, {separators[i] + 1, separators[i + 1]});
        items.push_back({tokens.front().range.begin, tokens.back().range.end});
    }
    return items;
}

/// The parameter as its list item writes it, its default argument left out
/// of `written`; nullopt where a macro writes any of it.
std::optional<WrittenParameter> written_parameter(CompilationUnit& unit,
                                                  const clang::ParmVarDecl* param,
                                                  LocalSourceRange item) {
    auto content = unit.focus_file().content();
    WrittenParameter written{.range = item};
    auto end = item.end;
    if(param->hasDefaultArg() && !param->hasInheritedDefaultArg()) {
        auto value = editable_range(unit, param->getDefaultArgRange());
        if(!value) {
            return std::nullopt;
        }
        written.default_argument = content.slice(value->begin, value->end).str();
        // The declarator ends at the last token before the `=`, which a
        // macro may write.
        auto declarator = tokens_in(unit, {item.begin, value->begin});
        if(declarator.size() < 2 || declarator.back().kind != clang::tok::equal) {
            return std::nullopt;
        }
        end = declarator[declarator.size() - 2].range.end;
    }
    if(param->getLocation().isMacroID()) {
        return std::nullopt;
    }
    auto text = content.slice(item.begin, end);
    // An unnamed parameter's location is where its name would go.
    auto at = unit.focus_file().written_offset(param->getLocation()).value_or(end);
    at = std::clamp(at, item.begin, end) - item.begin;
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
    auto items = parameter_items(unit, *list, decl->parameters());
    if(!items) {
        return;
    }
    for(auto [param, item]: views::zip(decl->parameters(), *items)) {
        if(param->isInvalidDecl() || param->isParameterPack()) {
            return;
        }
        auto written = written_parameter(unit, param, item);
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
