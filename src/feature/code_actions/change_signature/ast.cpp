module clice;

import :compile.compilation;
import :feature.code_actions;
import :feature.code_actions.action;
import :feature.code_actions.change_signature;
import :semantic.selection;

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
