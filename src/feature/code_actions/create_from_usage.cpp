module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :semantic.display;
import :semantic.selection;

namespace clice::feature::action {

namespace {

/// The diagnostics a call to a name nothing declares gets: an undeclared
/// identifier, corrected or not, a member the class lacks, and in C a
/// function declared implicitly.
bool undeclared_callee(std::uint32_t id) {
    namespace diag = clang::diag;
    switch(id) {
        case diag::err_undeclared_var_use:
        case diag::err_undeclared_var_use_suggest:
        case diag::err_no_member:
        case diag::err_no_member_suggest:
        case diag::ext_implicit_function_decl_c99:
        case diag::warn_implicit_function_decl: return true;
        default: return false;
    }
}

/// A call to a function to declare, as the compiler recovered it.
struct Usage {
    /// The node of the call.
    const SelectionTree::Node* node;

    /// The arguments of the call.
    llvm::SmallVector<const clang::Expr*, 4> arguments;

    /// The object a member is called on; null for a free function.
    const clang::Expr* object = nullptr;
};

/// The call whose callee the name at `name` spells: one recovered with no
/// declaration found (`foo(1)`, `s.foo(1)`), or with the one the compiler
/// corrected the name to or declared implicitly in C (`fooo(1)`).
std::optional<Usage> usage_at(CompilationUnit& unit,
                              const SelectionTree::Node* node,
                              LocalSourceRange name) {
    auto at_name = [&](clang::SourceLocation location) {
        auto range = editable_range(unit, location);
        return range && range->begin == name.begin;
    };
    for(; node && node->get<clang::Expr>(); node = node->parent) {
        if(const auto* recovered = node->get<clang::RecoveryExpr>()) {
            auto children = recovered->subExpressions();
            const auto* lookup =
                children.empty() ? nullptr
                                 : llvm::dyn_cast<clang::UnresolvedLookupExpr>(children.front());
            if(lookup && lookup->getNumDecls() == 0 && at_name(lookup->getNameLoc())) {
                return Usage{
                    node,
                    {children.begin() + 1, children.end()}
                };
            }
            continue;
        }
        const auto* call = node->get<clang::CallExpr>();
        if(!call || llvm::isa<clang::CXXOperatorCallExpr>(call)) {
            continue;
        }
        const auto* callee = call->getCallee()->IgnoreImpCasts();
        Usage usage{
            node,
            {call->arg_begin(), call->arg_end()}
        };
        if(const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(callee)) {
            if(at_name(named->getLocation())) {
                return usage;
            }
        } else if(const auto* member = llvm::dyn_cast<clang::RecoveryExpr>(callee)) {
            auto range = editable_range(unit, member->getSourceRange());
            auto children = member->subExpressions();
            if(range && children.size() == 1 && range->end == name.end) {
                usage.object = children.front();
                return usage;
            }
        }
        return std::nullopt;
    }
    return std::nullopt;
}

/// The type a parameter takes an argument of: by value, an array or a
/// function decayed to a pointer; a class by reference to const in C++,
/// keeping its `volatile`.
clang::QualType parameter_type(clang::ASTContext& context, const clang::Expr* argument) {
    auto type = argument->getType().getUnqualifiedType();
    if(type->isArrayType() || type->isFunctionType()) {
        return context.getDecayedType(type).getUnqualifiedType();
    }
    if(context.getLangOpts().CPlusPlus && type->isRecordType()) {
        return context.getLValueReferenceType(argument->getType().withConst());
    }
    return type;
}

/// The name an argument suggests for its parameter: the variable or
/// member it names.
llvm::StringRef suggested_name(const clang::Expr* argument) {
    argument = argument->IgnoreParenImpCasts();
    if(const auto* named = llvm::dyn_cast<clang::DeclRefExpr>(argument)) {
        if(llvm::isa<clang::VarDecl>(named->getDecl()) && named->getDecl()->getIdentifier()) {
            return named->getDecl()->getName();
        }
    } else if(const auto* member = llvm::dyn_cast<clang::MemberExpr>(argument)) {
        if(member->getMemberDecl()->getIdentifier()) {
            return member->getMemberDecl()->getName();
        }
    }
    return {};
}

/// The type the use takes the call's result as: none discarded, the
/// declared type of the variable it initializes or the value it is
/// assigned to, the return type of the function returning it, a truth
/// value as a condition. Nullopt where the use does not tell.
std::optional<clang::QualType> result_type(CompilationUnit& unit, const SelectionTree::Node& node) {
    auto& context = unit.context();
    const auto& use = node.outer_implicit();
    const auto* parent = use.parent;
    const auto* self = use.get<clang::Expr>();
    if(!parent || !self) {
        return std::nullopt;
    }
    auto truth = context.getLangOpts().CPlusPlus ? context.BoolTy : context.IntTy;
    auto stored = [](clang::QualType type) -> std::optional<clang::QualType> {
        if(type.isNull() || type->isDependentType() || type->getContainedDeducedType()) {
            return std::nullopt;
        }
        if(type->isLValueReferenceType() && !type.getNonReferenceType().isConstQualified()) {
            return type;
        }
        return type.getNonReferenceType().getUnqualifiedType();
    };
    // A statement of its own.
    if(parent->get<clang::CompoundStmt>()) {
        return context.VoidTy;
    }
    if(const auto* statement = parent->get<clang::IfStmt>();
       statement && (statement->getThen() == self || statement->getElse() == self)) {
        return context.VoidTy;
    }
    if(const auto* statement = parent->get<clang::ForStmt>();
       statement && (statement->getBody() == self || statement->getInc() == self)) {
        return context.VoidTy;
    }
    if(const auto* statement = parent->get<clang::WhileStmt>();
       statement && statement->getBody() == self) {
        return context.VoidTy;
    }
    if(const auto* var = parent->get<clang::VarDecl>(); var && var->getInit() == self) {
        return stored(var->getType());
    }
    if(parent->get<clang::ReturnStmt>()) {
        const auto* function = llvm::dyn_cast<clang::FunctionDecl>(&node.decl_context());
        if(!function) {
            return std::nullopt;
        }
        auto type = function->getReturnType();
        if(type->isDependentType() || type->getContainedDeducedType()) {
            return std::nullopt;
        }
        return type;
    }
    if(const auto* op = parent->get<clang::BinaryOperator>()) {
        if(op->getRHS() == self && op->getOpcode() == clang::BO_Assign) {
            return stored(op->getLHS()->getType());
        }
        if(op->isLogicalOp()) {
            return truth;
        }
        return std::nullopt;
    }
    if(const auto* op = parent->get<clang::UnaryOperator>();
       op && op->getOpcode() == clang::UO_LNot) {
        return truth;
    }
    if(const auto* statement = parent->get<clang::IfStmt>();
       statement && statement->getCond() == self) {
        return truth;
    }
    if(const auto* statement = parent->get<clang::WhileStmt>();
       statement && statement->getCond() == self) {
        return truth;
    }
    if(const auto* statement = parent->get<clang::DoStmt>();
       statement && statement->getCond() == self) {
        return truth;
    }
    if(const auto* statement = parent->get<clang::ForStmt>();
       statement && statement->getCond() == self) {
        return truth;
    }
    if(const auto* conditional = parent->get<clang::ConditionalOperator>();
       conditional && conditional->getCond() == self) {
        return truth;
    }
    return std::nullopt;
}

/// The parameter list declaring the arguments' types in `from`, at `at`,
/// each named after what it passes when that is free; nullopt when a type
/// has no spelling there.
std::optional<std::string> parameter_list(CompilationUnit& unit,
                                          llvm::ArrayRef<const clang::Expr*> arguments,
                                          llvm::StringRef function,
                                          const clang::DeclContext* from,
                                          clang::SourceLocation at) {
    auto& context = unit.context();
    // No parameter takes a name a type of the list spells, which it would
    // hide (`int Foo, const Foo& x`), or a template parameter's of the
    // scope.
    llvm::StringSet<> taken{function};
    for(const auto* argument: arguments) {
        if(argument->containsErrors() || argument->isTypeDependent() ||
           argument->getType()->isVoidType() || argument->getType()->isPlaceholderType()) {
            return std::nullopt;
        }
        auto spelled = type_name(context, parameter_type(context, argument), from, at);
        if(!spelled) {
            return std::nullopt;
        }
        llvm::StringRef rest = *spelled;
        auto identifier = [](char c) {
            return clang::isAsciiIdentifierContinue(c);
        };
        while(!rest.empty()) {
            rest = rest.drop_until(identifier);
            auto word = rest.take_while(identifier);
            taken.insert(word);
            rest = rest.drop_front(word.size());
        }
    }
    for(const auto* scope = from; scope; scope = scope->getParent()) {
        if(const auto* params = llvm::cast<clang::Decl>(scope)->getDescribedTemplateParams()) {
            for(const auto* param: *params) {
                taken.insert(param->getName());
            }
        }
    }
    std::string list;
    for(auto [index, argument]: views::enumerate(arguments)) {
        auto name = suggested_name(argument);
        if(!name.empty() && !taken.insert(name).second) {
            name = {};
        }
        auto type = parameter_type(context, argument);
        auto spelled = type_name(context, type, from, at, name);
        if(!spelled || !declared_before(unit, type, at)) {
            return std::nullopt;
        }
        if(index) {
            list += ", ";
        }
        list += *spelled;
    }
    return list;
}

/// The qualifiers a member function called on an object of `type` takes.
std::string qualifiers(clang::QualType type) {
    std::string qualifiers;
    if(type.isConstQualified()) {
        qualifiers += " const";
    }
    if(type.isVolatileQualified()) {
        qualifiers += " volatile";
    }
    return qualifiers;
}

/// Whether the call is evaluated as the program compiles, which a
/// function only declared cannot be: in a `constexpr` or `constinit`
/// variable's initializer, a `constexpr` function, a static assertion, a
/// template argument.
bool constant_evaluated(const SelectionTree::Node& node) {
    for(const auto* current = &node; current; current = current->parent) {
        if(const auto* var = current->get<clang::VarDecl>();
           var && (var->isConstexpr() || var->hasAttr<clang::ConstInitAttr>())) {
            return true;
        }
        if(const auto* function = current->get<clang::FunctionDecl>()) {
            return function->isConstexpr();
        }
        if(current->get<clang::StaticAssertDecl>() || current->get<clang::TemplateArgumentLoc>()) {
            return true;
        }
    }
    return false;
}

}  // namespace

void create_from_usage(CompilationUnit& unit,
                       LocalSourceRange selection,
                       std::vector<CodeAction>& out) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    auto& context = unit.context();
    const auto& lexical = focus.lexical();
    for(const auto& diagnostic: unit.diagnostics()) {
        if(!undeclared_callee(diagnostic.id.value) || !focus.contains(diagnostic.fid) ||
           !diagnostic.range.valid() || !diagnostic.range.intersects(selection)) {
            continue;
        }
        auto index = lexical.token_at(diagnostic.range.begin);
        if(index == lexical.tokens.size()) {
            continue;
        }
        const auto& token = lexical.tokens[index];
        auto next = code_after(lexical.tokens, index);
        auto previous = code_before(lexical.tokens, index);
        if(token.range.begin != diagnostic.range.begin ||
           focus.kind(token) != clang::tok::identifier || !next ||
           focus.kind(lexical.tokens[*next]) != clang::tok::l_paren ||
           (previous && focus.kind(lexical.tokens[*previous]) == clang::tok::coloncolon)) {
            continue;
        }
        auto name = token.text(content);
        auto tree = SelectionTree::create_right(unit, token.range);
        auto usage = usage_at(unit, tree.common_ancestor(), token.range);
        if(!usage) {
            continue;
        }
        auto result = result_type(unit, *usage->node);
        if(!result || constant_evaluated(*usage->node)) {
            continue;
        }

        if(!usage->object) {
            // A standard library function's header declares it: the include
            // is the fix (add_include).
            namespace stdlib = clang::tooling::stdlib;
            auto language = unit.lang_options().CPlusPlus ? stdlib::Lang::CXX : stdlib::Lang::C;
            if(stdlib::Symbol::named("", name, language) ||
               stdlib::Symbol::named("std::", name, language)) {
                continue;
            }
            const auto* top = file_scope_decl_at(unit, token.range.begin);
            auto lines = top ? declaration_lines(unit, top) : std::nullopt;
            if(!lines || lines->file != focus.file()) {
                continue;
            }
            // A declaration of the name past the call is the one to move up:
            // a signature from the call would conflict with it. C's implicit
            // declaration is no written one.
            const auto* from = top->getLexicalDeclContext();
            if(ranges::any_of(unqualified_lookup(from, &context.Idents.get(name)),
                              [](const clang::Decl* found) { return !found->isImplicit(); })) {
                continue;
            }
            auto offset = lines->range.begin;
            auto at = unit.create_location(focus.file(), offset);
            auto parameters = parameter_list(unit, usage->arguments, name, from, at);
            auto returned = type_name(context, *result, from, at);
            if(!parameters || !returned || llvm::StringRef(*returned).contains("(") ||
               !declared_before(unit, *result, at)) {
                continue;
            }
            out.push_back(CodeAction{
                .title = std::format("Declare function '{}'", name),
                .kind = protocol::CodeActionKind::QuickFix,
                .edits = {{{offset, offset},
                           std::format("{}{} {}({});\n\n",
                                       line_indent(content, offset),
                                       *returned,
                                       name,
                                       *parameters)}},
            });
            continue;
        }

        // A class's own `operator->` leads to another class.
        auto object_type = usage->object->getType();
        bool arrow = previous && focus.kind(lexical.tokens[*previous]) == clang::tok::arrow;
        if(arrow != object_type->isPointerType()) {
            continue;
        }
        if(arrow) {
            object_type = object_type->getPointeeType();
        }
        const auto* record = object_type->getAsCXXRecordDecl();
        if(!record || !record->hasDefinition() || record->isLambda() ||
           object_type->isDependentType()) {
            continue;
        }
        record = record->getDefinition();
        // A class template's specialization takes the member in the template,
        // whose names the declaration is spelled among.
        if(const auto* pattern = record->getTemplateInstantiationPattern()) {
            record = pattern;
        }
        auto at = record->getBraceRange().getEnd();
        auto parameters = parameter_list(unit, usage->arguments, name, record, at);
        auto returned = type_name(context, *result, record, at);
        if(!parameters || !returned || llvm::StringRef(*returned).contains("(") ||
           !declared_before(unit, *result, at)) {
            continue;
        }
        auto inside = record->Encloses(&usage->node->decl_context());
        auto member = insert_members(unit,
                                     record,
                                     Member{inside ? clang::AS_private : clang::AS_public,
                                            std::format("{} {}({}){};",
                                                        *returned,
                                                        name,
                                                        *parameters,
                                                        qualifiers(object_type))});
        if(!member) {
            continue;
        }
        CodeAction action{
            .title = std::format("Declare '{}' in '{}'",
                                 name,
                                 display::name_of(record, {.qualified = false})),
            .kind = protocol::CodeActionKind::QuickFix,
        };
        add_edits(unit, action, {std::move(*member)});
        out.push_back(std::move(action));
    }
}

}  // namespace clice::feature::action
