module clice;

import :semantic.decls;
import :semantic.template_resolver.deduction;
import :semantic.template_resolver.instantiator;
import :semantic.types;

namespace clice::types {

namespace {

using ReflectionKind = decltype(clang::APValue().getReflectionOperandKind());

bool same_reflection(const clang::APValue& lhs, const clang::APValue& rhs) {
    llvm::FoldingSetNodeID left;
    llvm::FoldingSetNodeID right;
    lhs.Profile(left);
    rhs.Profile(right);
    return left == right;
}

clang::Expr* constant_value(clang::ASTContext& context,
                            clang::SourceLocation location,
                            clang::QualType type,
                            const clang::APValue& value) {
    auto* source = new (context) clang::OpaqueValueExpr(location, type, clang::VK_PRValue);
    return clang::ConstantExpr::Create(context, source, value);
}

bool meta_function(const clang::FunctionDecl* function, llvm::StringRef name) {
    if(!function || !function->getIdentifier() || function->getName() != name) {
        return false;
    }
    auto* scope = llvm::dyn_cast<clang::NamespaceDecl>(function->getDeclContext());
    return scope && scope->getIdentifier() && scope->getName() == "meta" &&
           scope->isInStdNamespace();
}

clang::TemplateArgument spliced_argument(clang::ASTContext& context, const clang::APValue& value) {
    if(!value.isReflection()) {
        return {};
    }
    auto* operand = value.getReflectionOpaqueOperand();
    switch(value.getReflectionOperandKind()) {
        case ReflectionKind::Type:
            return clang::TemplateArgument(
                static_cast<const clang::TypeSourceInfo*>(operand)->getType());
        case ReflectionKind::Declaration: {
            auto* decl =
                llvm::dyn_cast<clang::TemplateDecl>(static_cast<const clang::NamedDecl*>(operand));
            if(decl) {
                return clang::TemplateArgument(
                    clang::TemplateName(const_cast<clang::TemplateDecl*>(decl)));
            }
            return {};
        }
        case ReflectionKind::Value: {
            auto* constant = static_cast<const clang::UnnamedGlobalConstantDecl*>(operand);
            return clang::TemplateArgument(context, constant->getType(), constant->getValue());
        }
        default: return {};
    }
}

std::optional<llvm::ArrayRef<clang::TemplateArgument>>
    template_arguments_of(const clang::APValue& value) {
    if(!value.isReflection() || value.getReflectionOperandKind() != ReflectionKind::Type) {
        return std::nullopt;
    }
    auto* source = static_cast<const clang::TypeSourceInfo*>(value.getReflectionOpaqueOperand());
    auto type = source->getType();
    auto* written = type->getAs<clang::TemplateSpecializationType>();
    if(written && written->isTypeAlias()) {
        return written->template_arguments();
    }
    if(auto* spec = llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
           type->getAsCXXRecordDecl())) {
        return spec->getTemplateArgs().asArray();
    }
    if(written) {
        return written->template_arguments();
    }
    return std::nullopt;
}

bool standard_array(clang::QualType type) {
    const clang::NamedDecl* decl = type->getAsCXXRecordDecl();
    if(!decl) {
        auto* spec = type->getAs<clang::TemplateSpecializationType>();
        decl = spec ? spec->getTemplateName().getAsTemplateDecl() : nullptr;
    }
    return decl && decl->getIdentifier() && decl->getIdentifier()->isStr("array") &&
           decl->isInStdNamespace();
}

bool constant_variable(const clang::VarDecl* var) {
    if(!var) {
        return false;
    }
    auto type = var->getType();
    return var->isConstexpr() || (var->isLocalVarDecl() && var->hasInit() &&
                                  type.isConstQualified() && !type.isVolatileQualified());
}

bool reads_local(const clang::Stmt* stmt) {
    if(auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(stmt)) {
        auto* variable = llvm::dyn_cast<clang::VarDecl>(ref->getDecl());
        return variable && variable->isLocalVarDecl();
    }
    return ranges::any_of(stmt->children(),
                          [](const auto* child) { return child && reads_local(child); });
}

clang::CallExpr* rebuild_call(clang::ASTContext& context,
                              const clang::CallExpr* call,
                              const clang::FunctionDecl* fn,
                              clang::Expr* object,
                              llvm::ArrayRef<clang::Expr*> args) {
    auto* op = llvm::dyn_cast<clang::CXXOperatorCallExpr>(call);
    auto result = fn->getReturnType();
    auto type = result.getNonReferenceType();
    auto kind = clang::Expr::getValueKindForType(result);
    if(object && !op) {
        auto* method = llvm::cast<clang::CXXMethodDecl>(fn);
        auto* access = clang::MemberExpr::CreateImplicit(context,
                                                         object,
                                                         false,
                                                         const_cast<clang::CXXMethodDecl*>(method),
                                                         context.BoundMemberTy,
                                                         clang::VK_PRValue,
                                                         clang::OK_Ordinary);
        return clang::CXXMemberCallExpr::Create(context,
                                                access,
                                                args,
                                                type,
                                                kind,
                                                call->getRParenLoc(),
                                                {});
    }
    auto* target = const_cast<clang::Expr*>(call->getCallee());
    if(!target->getType()->isFunctionPointerType()) {
        auto* ref = clang::DeclRefExpr::Create(context,
                                               {},
                                               {},
                                               const_cast<clang::FunctionDecl*>(fn),
                                               false,
                                               target->getExprLoc(),
                                               fn->getType(),
                                               clang::VK_LValue);
        target = clang::ImplicitCastExpr::Create(context,
                                                 context.getPointerType(fn->getType()),
                                                 clang::CK_FunctionToPointerDecay,
                                                 ref,
                                                 nullptr,
                                                 clang::VK_PRValue,
                                                 {});
    }
    if(op) {
        return clang::CXXOperatorCallExpr::Create(context,
                                                  op->getOperator(),
                                                  target,
                                                  args,
                                                  type,
                                                  kind,
                                                  op->getOperatorLoc(),
                                                  {});
    }
    return clang::CallExpr::Create(context, target, args, type, kind, call->getRParenLoc(), {});
}

}  // namespace

std::optional<llvm::APSInt>
    PseudoInstantiator::reflection_comparison(const clang::BinaryOperator* comparison) {
    auto type = expr_type(comparison->getLHS());
    if(type.isNull() || !type->isMetaInfoType()) {
        return std::nullopt;
    }
    auto lhs = reflection(comparison->getLHS());
    auto rhs = reflection(comparison->getRHS());
    if(!lhs.isReflection() || !rhs.isReflection()) {
        return std::nullopt;
    }
    bool equal = same_reflection(lhs, rhs);
    return llvm::APSInt(llvm::APInt(1, equal == (comparison->getOpcode() == clang::BO_EQ)), true);
}

clang::APValue PseudoInstantiator::reflection(const clang::VarDecl* variable) {
    if(!constant_variable(variable)) {
        return {};
    }
    if(auto* init = variable->getInit()) {
        return reflection(init);
    }
    auto* owner =
        llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(variable->getDeclContext());
    auto* pattern = variable->getInstantiatedFromStaticDataMember();
    if(!pattern || !owner) {
        return {};
    }
    auto frames = push_specialization(owner);
    auto value = reflection(pattern);
    stack.truncate(frames);
    return value;
}

clang::APValue PseudoInstantiator::reflection(const clang::TemplateArgument& argument) {
    if(argument.getKind() == clang::TemplateArgument::StructuralValue) {
        return argument.getAsStructuralValue();
    }
    if(argument.getKind() == clang::TemplateArgument::Expression) {
        return reflection(argument.getAsExpr());
    }
    return {};
}

clang::QualType
    PseudoInstantiator::reflected_specialization(clang::NamedDecl* target,
                                                 llvm::ArrayRef<clang::TemplateArgumentLoc> written,
                                                 Policy policy) {
    if(!llvm::isa_and_present<clang::ClassTemplateDecl, clang::TypeAliasTemplateDecl>(target)) {
        return {};
    }
    llvm::SmallVector<clang::TemplateArgument, 4> arguments;
    for(const auto& arg: written) {
        arguments.push_back(arg.getArgument());
    }
    llvm::SmallVector<clang::TemplateArgument, 4> rewritten;
    rewrite_arguments(arguments, rewritten, policy);
    return make_specialization(clang::TemplateName(llvm::cast<clang::TemplateDecl>(target)),
                               rewritten);
}

clang::APValue PseudoInstantiator::reflection_operand(const clang::CXXReflectExpr* operand) {
    auto frames = stack.size();
    auto restore = llvm::make_scope_exit([&] { stack.truncate(frames); });
    clang::QualType type;
    if(auto* name = llvm::dyn_cast_if_present<clang::DependentScopeDeclRefExpr>(
           operand->getDependentOperand())) {
        auto members = lookup(name->getQualifier(), name->getDeclName());
        if(!members.isSingleResult()) {
            return {};
        }
        auto* decl = members.front()->getUnderlyingDecl();
        if(name->hasTemplateKeyword()) {
            if(auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(decl);
               record && record->isInjectedClassName()) {
                auto* owner = llvm::cast<clang::CXXRecordDecl>(record->getDeclContext());
                auto* spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(owner);
                decl = spec ? spec->getSpecializedTemplate() : owner->getDescribedClassTemplate();
            }
            if(!llvm::isa_and_present<clang::TemplateDecl>(decl)) {
                return {};
            }
        }
        if(name->hasExplicitTemplateArgs()) {
            type = reflected_specialization(decl, name->template_arguments(), Policy::Resolve);
        } else if(auto* named = llvm::dyn_cast<clang::TypeDecl>(decl)) {
            type = declared_type(named);
        } else {
            return clang::APValue(ReflectionKind::Declaration, decl->getCanonicalDecl());
        }
    } else if(operand->getKind() == ReflectionKind::Type) {
        type = operand->getTypeSourceInfo()->getType();
    }
    if(type.isNull()) {
        return {};
    }
    type = resolve(substitute(type));
    if(type->isDependentType()) {
        return {};
    }
    return clang::APValue(ReflectionKind::Type, context.getTrivialTypeSourceInfo(type));
}

bool PseudoInstantiator::visit_reflections(const clang::Expr* source,
                                           llvm::function_ref<bool(const clang::Expr*)> visit) {
    auto frames = stack.size();
    auto restore = llvm::make_scope_exit([&] { stack.truncate(frames); });
    source = source->IgnoreImplicit()->IgnoreParens();
    if(auto* var = llvm::dyn_cast_if_present<clang::VarDecl>(referenced_decl(source))) {
        if(!constant_variable(var) || !var->getInit() ||
           (!var->getType()->isArrayType() && !standard_array(var->getType()))) {
            return false;
        }
        source = var->getInit();
    }
    if(auto* wrapper = llvm::dyn_cast<clang::CXXStdInitializerListExpr>(source)) {
        source = wrapper->getSubExpr()->IgnoreImplicit();
    }
    auto* list = llvm::dyn_cast<clang::InitListExpr>(source);
    if(!list) {
        return false;
    }
    if(list->getNumInits() == 1) {
        if(auto* elements = llvm::dyn_cast_if_present<clang::InitListExpr>(list->getInit(0))) {
            list = elements;
        }
    }
    for(auto* init: list->inits()) {
        auto* expansion = llvm::dyn_cast_if_present<clang::PackExpansionExpr>(init);
        if(!init || !(expansion ? visit_expansion(expansion, visit) : visit(init))) {
            return false;
        }
    }
    return true;
}

clang::APValue PseudoInstantiator::reflection_element(const clang::Expr* source,
                                                      const clang::Expr* index) {
    auto position = element_index(index);
    if(!position) {
        return {};
    }
    clang::APValue value;
    visit_reflections(source, [&](const clang::Expr* element) {
        if(*position == 0) {
            value = reflection(element);
            return false;
        }
        *position -= 1;
        return true;
    });
    return value;
}

clang::Expr* PseudoInstantiator::reflection_substitution(const clang::CallExpr* call) {
    auto* target = reflected_decl(call->getArg(0));
    if(!llvm::isa_and_present<clang::ClassTemplateDecl, clang::TypeAliasTemplateDecl>(target)) {
        return nullptr;
    }
    auto* templ = llvm::cast<clang::TemplateDecl>(target);
    auto* params = templ->getTemplateParameters();
    llvm::SmallVector<clang::TemplateArgument, 4> args;
    unsigned index = 0;
    auto append = [&](const clang::TemplateArgument& argument) {
        if(index >= params->size() || argument.isNull()) {
            return false;
        }
        auto* param = params->getParam(index);
        if(llvm::isa<clang::TemplateTypeParmDecl>(param) !=
               (argument.getKind() == clang::TemplateArgument::Type) ||
           llvm::isa<clang::TemplateTemplateParmDecl>(param) !=
               (argument.getKind() == clang::TemplateArgument::Template)) {
            return false;
        }
        args.push_back(argument);
        if(!param->isTemplateParameterPack()) {
            index += 1;
        }
        return true;
    };
    auto* source = call->getArg(1)->IgnoreImplicit()->IgnoreParens();
    if(auto* range = llvm::dyn_cast<clang::CallExpr>(source)) {
        auto frames = stack.size();
        auto* function = call_candidates(range).single_function();
        stack.truncate(frames);
        if(!meta_function(function, "template_arguments_of") || range->getNumArgs() != 1) {
            return nullptr;
        }
        auto arguments = template_arguments_of(reflection(range->getArg(0)));
        if(!arguments) {
            return nullptr;
        }
        for(auto& argument: *arguments) {
            auto elements = argument.getKind() == clang::TemplateArgument::Pack
                                ? argument.pack_elements()
                                : TemplateArguments(argument);
            for(auto& element: elements) {
                if(!append(element)) {
                    return nullptr;
                }
            }
        }
    } else if(!visit_reflections(source, [&](const clang::Expr* expr) {
                  return append(spliced_argument(context, reflection(expr)));
              })) {
        return nullptr;
    }
    auto type = make_specialization(clang::TemplateName(templ), args);
    if(type.isNull()) {
        return nullptr;
    }
    return constant_value(
        context,
        call->getExprLoc(),
        context.MetaInfoTy,
        clang::APValue(ReflectionKind::Type, context.getTrivialTypeSourceInfo(type)));
}

clang::APValue PseudoInstantiator::reflection(const clang::Expr* expr) {
    if(expr->containsErrors()) {
        return {};
    }
    steps += 1;
    if(evaluating > 8 || steps > step_budget) {
        give_up(evaluating > 8 ? Trouble::Evaluation : Trouble::Steps);
        return {};
    }
    evaluating += 1;
    auto done = llvm::make_scope_exit([&] { evaluating -= 1; });
    expr = expr->IgnoreParenImpCasts();
    if(auto* param = referenced_nttp(expr)) {
        auto* argument = bound_argument(param, param->getDepth(), param->getIndex());
        return argument ? reflection(*argument) : clang::APValue();
    }
    if(!expr->isValueDependent()) {
        if(!expr->getType()->isMetaInfoType()) {
            return {};
        }
        auto value = reflection_result(expr);
        if(!invocation || value.isReflection()) {
            return value;
        }
    }
    if(auto* forwarded = llvm::dyn_cast<clang::SubstNonTypeTemplateParmExpr>(expr)) {
        return reflection(forwarded->getReplacement());
    }
    if(auto* branch = llvm::dyn_cast<clang::ConditionalOperator>(expr)) {
        auto condition = evaluate(branch->getCond());
        if(!condition) {
            return {};
        }
        return reflection(condition->getBoolValue() ? branch->getTrueExpr()
                                                    : branch->getFalseExpr());
    }
    if(auto* pack = llvm::dyn_cast<clang::PackIndexingExpr>(expr)) {
        auto index = element_index(pack->getIndexExpr());
        if(!index) {
            return {};
        }
        if(pack->isFullySubstituted()) {
            auto elements = pack->getExpressions();
            return *index < elements.size() ? reflection(elements[*index]) : clang::APValue();
        }
        auto* param = referenced_nttp(pack->getPackIdExpression());
        if(!param) {
            return {};
        }
        auto values = bound_pack({param, param->getDepth(), param->getIndex()});
        return values && *index < values->size() ? reflection((*values)[*index]) : clang::APValue();
    }
    if(auto* access = llvm::dyn_cast<clang::ArraySubscriptExpr>(expr)) {
        return reflection_element(access->getBase(), access->getIdx());
    }
    if(auto* access = llvm::dyn_cast<clang::CXXOperatorCallExpr>(expr);
       access && access->getOperator() == clang::OO_Subscript && access->getNumArgs() == 2 &&
       standard_array(access->getArg(0)->getType())) {
        return reflection_element(access->getArg(0), access->getArg(1));
    }
    if(auto* lookup = llvm::dyn_cast<clang::UnresolvedLookupExpr>(expr);
       auto* variable = variable_template(lookup)) {
        auto arguments = resolved_arguments(lookup->template_arguments());
        clang::APValue common;
        bool agrees = visit_variable(variable, arguments, [&](const clang::VarDecl* var) {
            auto value = reflection(var);
            if(!value.isReflection() ||
               (common.isReflection() && !same_reflection(common, value))) {
                return false;
            }
            common = std::move(value);
            return true;
        });
        return agrees ? std::move(common) : clang::APValue();
    }
    if(llvm::isa<clang::DeclRefExpr, clang::DependentScopeDeclRefExpr>(expr)) {
        auto frames = stack.size();
        auto restore = llvm::make_scope_exit([&] { stack.truncate(frames); });
        return reflection(llvm::dyn_cast_if_present<clang::VarDecl>(referenced_decl(expr)));
    }
    if(auto* operand = llvm::dyn_cast<clang::CXXReflectExpr>(expr)) {
        return reflection_operand(operand);
    }
    auto* call = llvm::dyn_cast<clang::CallExpr>(expr);
    if(!call) {
        return {};
    }
    auto* bound = reflection_call(call);
    return bound && bound->getType()->isMetaInfoType() ? reflection_result(bound)
                                                       : clang::APValue();
}

clang::APValue PseudoInstantiator::reflection_result(const clang::Expr* expr) {
    if(expr->isValueDependent() || expr->containsErrors()) {
        return {};
    }
    if(expr->isGLValue()) {
        expr = clang::ImplicitCastExpr::Create(context,
                                               expr->getType().getUnqualifiedType(),
                                               clang::CK_LValueToRValue,
                                               const_cast<clang::Expr*>(expr),
                                               nullptr,
                                               clang::VK_PRValue,
                                               {});
    }
    if(invocation && !invocation->arguments.empty() && !reads_local(expr)) {
        read_frame(invocation->frame);
        clang::APValue value;
        if(!expr->EvaluateWithSubstitution(value,
                                           context,
                                           invocation->function,
                                           invocation->arguments)) {
            return {};
        }
        return value;
    }
    clang::Expr::EvalResult result;
    if(!expr->EvaluateAsConstantExpr(result, context)) {
        return {};
    }
    return std::move(result.Val);
}

clang::Expr* PseudoInstantiator::reflection_argument(const clang::Expr* arg, clang::QualType type) {
    if(type->isReferenceType()) {
        auto* temporary = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(arg->IgnoreParens());
        if(!temporary) {
            return nullptr;
        }
        auto object = type.getNonReferenceType();
        auto* value = reflection_argument(temporary->getSubExpr(), object);
        return value ? new (context)
                           clang::MaterializeTemporaryExpr(object, value, temporary->isLValue())
                     : nullptr;
    }
    if((!invocation || (!type->isMetaInfoType() && !type->isIntegerType())) &&
       !arg->isValueDependent() && arg->isPRValue() &&
       context.hasSameUnqualifiedType(type, arg->getType())) {
        return const_cast<clang::Expr*>(arg);
    }
    clang::APValue value;
    if(type->isMetaInfoType()) {
        value = reflection(arg);
        if(!value.isReflection()) {
            return nullptr;
        }
    } else if(type->isIntegerType()) {
        auto number = evaluate(arg);
        if(!number) {
            return nullptr;
        }
        value = clang::APValue(*convert_integral(context, *number, type));
    } else {
        return nullptr;
    }
    return constant_value(context, arg->getExprLoc(), type, value);
}

clang::Expr* PseudoInstantiator::reflection_object(const clang::Expr* base) {
    auto* object = base->IgnoreImplicit()->IgnoreParens();
    auto* ref = llvm::dyn_cast<clang::DeclRefExpr>(object);
    auto* var = ref ? llvm::dyn_cast<clang::VarDecl>(ref->getDecl()) : nullptr;
    if(invocation && constant_variable(var) && var->getDeclContext() == invocation->function &&
       var->getInit()) {
        object = var->getInit()->IgnoreImplicit()->IgnoreParens();
    } else if(!base->isValueDependent()) {
        return const_cast<clang::Expr*>(base);
    }
    auto* range = llvm::dyn_cast<clang::CallExpr>(object);
    auto* bound = range ? reflection_call(range) : nullptr;
    if(!bound || !bound->isPRValue() ||
       !context.hasSameUnqualifiedType(bound->getType(), base->getType())) {
        return nullptr;
    }
    return new (context) clang::MaterializeTemporaryExpr(bound->getType(), bound, base->isLValue());
}

const clang::FunctionDecl* PseudoInstantiator::bind_reflection_template(
    const clang::FunctionDecl* fn,
    const clang::CallExpr* call,
    llvm::ArrayRef<CallArgument> passed,
    llvm::SmallVectorImpl<clang::TemplateArgument>& arguments) {
    auto* templ = fn->getDescribedFunctionTemplate();
    if(!templ || !fn->isConsteval()) {
        return nullptr;
    }
    auto written = decls::explicit_template_arguments(call->getCallee()->IgnoreParenImpCasts());
    auto bound = function_arguments(templ, written, passed);
    rewrite_arguments(bound, arguments, Policy::Resolve);
    auto* params = templ->getTemplateParameters();
    if(arguments.size() != params->size() ||
       ranges::any_of(arguments, &clang::TemplateArgument::isDependent)) {
        return nullptr;
    }
    push_parameters(templ, arguments);
    if(constraints_satisfied(fn) != true) {
        return nullptr;
    }
    auto canonical = canonical_arguments(context, params, arguments);
    void* position = nullptr;
    if(auto* spec = templ->findSpecialization(canonical, position);
       spec && spec->getTemplateSpecializationKind() == clang::TSK_ExplicitSpecialization &&
       sees(spec)) {
        return spec->isConstexpr() && !spec->isDeleted() ? spec : nullptr;
    }
    auto* definition = fn->getDefinition();
    if(!definition || !sees(definition)) {
        return nullptr;
    }
    return definition;
}

const clang::Expr* PseudoInstantiator::reflection_return(const clang::Stmt* body) {
    const clang::Expr* result = nullptr;
    auto falls_through = [&](this auto& visit, const clang::Stmt* stmt) -> bool {
        if(auto* returned = llvm::dyn_cast<clang::ReturnStmt>(stmt)) {
            result = returned->getRetValue();
            return false;
        }
        if(auto* block = llvm::dyn_cast<clang::CompoundStmt>(stmt)) {
            for(auto* child: block->body()) {
                if(!visit(child)) {
                    return false;
                }
            }
            return true;
        }
        if(auto* branch = llvm::dyn_cast<clang::IfStmt>(stmt)) {
            bool take_then = !branch->isNegatedConsteval();
            if(!branch->isConsteval()) {
                if(branch->getInit() || branch->getConditionVariable() ||
                   (!branch->isConstexpr() && !invocation)) {
                    return false;
                }
                auto condition = evaluate(branch->getCond());
                if(!condition) {
                    return false;
                }
                take_then = !condition->isZero();
            }
            auto* selected = take_then ? branch->getThen() : branch->getElse();
            return !selected || visit(selected);
        }
        if(auto* declarations = llvm::dyn_cast<clang::DeclStmt>(stmt)) {
            return ranges::all_of(declarations->decls(), [](const clang::Decl* decl) {
                return llvm::isa<clang::TypedefNameDecl>(decl) ||
                       constant_variable(llvm::dyn_cast<clang::VarDecl>(decl));
            });
        }
        return llvm::isa<clang::NullStmt>(stmt);
    };
    falls_through(body);
    return result;
}

clang::Expr* PseudoInstantiator::reflection_call(const clang::CallExpr* call) {
    auto frames = stack.size();
    auto restore = llvm::make_scope_exit([&] { stack.truncate(frames); });
    auto callees = call_candidates(call);
    stack.truncate(frames);
    auto* fn = callees.single_function();
    if(!fn || fn->isInvalidDecl() || fn->isDeleted() ||
       (!fn->isConstexpr() && !fn->getBuiltinID())) {
        return nullptr;
    }
    if(call->getNumArgs() == 2 && meta_function(fn, "substitute")) {
        return reflection_substitution(call);
    }
    auto* templ = fn->getDescribedFunctionTemplate();
    llvm::SmallVector<clang::TemplateArgument, 4> bindings;
    if(fn->isDependentContext()) {
        fn = bind_reflection_template(fn, call, callees.argument_types(), bindings);
        if(!fn) {
            return nullptr;
        }
    }
    auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(fn);
    auto* op = llvm::dyn_cast<clang::CXXOperatorCallExpr>(call);
    auto* member = llvm::dyn_cast<clang::CXXMemberCallExpr>(call);
    bool instance = method && method->isImplicitObjectMemberFunction();
    unsigned offset = instance && op ? 1 : 0;
    if(fn->getNumParams() + offset < call->getNumArgs()) {
        return nullptr;
    }
    auto result = fn->getReturnType();
    if(!instance && !fn->isDependentContext() && !result.getNonReferenceType()->isMetaInfoType() &&
       !ranges::any_of(fn->parameters(),
                       [](const auto* param) { return param->getType()->isMetaInfoType(); })) {
        return nullptr;
    }
    llvm::SmallVector<clang::Expr*, 4> args;
    clang::Expr* object = nullptr;
    if(instance) {
        if(op && op->getOperator() == clang::OO_Subscript) {
            object = reflection_object(call->getArg(0));
            args.push_back(object);
        } else if(member) {
            auto* access = llvm::dyn_cast<clang::MemberExpr>(member->getCallee()->IgnoreParens());
            if(access && !access->isArrow()) {
                object = reflection_object(access->getBase());
            }
        }
        if(!object) {
            return nullptr;
        }
    }
    for(auto [index, param]: views::enumerate(fn->parameters())) {
        const clang::Expr* source = nullptr;
        bool written = index + offset < call->getNumArgs();
        if(written) {
            source = call->getArg(index + offset);
        } else if(param->hasDefaultArg() && !param->hasUnparsedDefaultArg() &&
                  !param->hasUninstantiatedDefaultArg()) {
            source = param->getDefaultArg();
        } else {
            return nullptr;
        }
        auto type = substitute(param->getType());
        if(written && templ) {
            stack.truncate(frames);
        }
        auto* arg = reflection_argument(source, type);
        if(!arg) {
            return nullptr;
        }
        if(written && templ) {
            push_parameters(templ, bindings);
        }
        args.push_back(arg);
    }
    if(fn->isDependentContext()) {
        Invocation current{.function = fn, .arguments = args, .frame = frames};
        llvm::SaveAndRestore<const Invocation*> reset(invocation, &current);
        auto* returned = reflection_return(fn->getBody());
        if(!returned) {
            return nullptr;
        }
        auto type = result->getContainedAutoType() ? expr_type(returned) : substitute(result);
        if(type.isNull() || (!type->isMetaInfoType() && !type->isIntegerType())) {
            return nullptr;
        }
        return reflection_argument(returned, type.getUnqualifiedType());
    }
    return rebuild_call(context, call, fn, object, args);
}

clang::NamedDecl* PseudoInstantiator::reflected_decl(const clang::Expr* selector) {
    auto value = reflection(selector);
    if(!value.isReflection()) {
        return nullptr;
    }
    auto kind = value.getReflectionOperandKind();
    if(kind != ReflectionKind::Declaration && kind != ReflectionKind::Object &&
       kind != ReflectionKind::Value) {
        return nullptr;
    }
    return const_cast<clang::NamedDecl*>(
        static_cast<const clang::NamedDecl*>(value.getReflectionOpaqueOperand()));
}

}  // namespace clice::types
