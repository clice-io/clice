module clice;

import :semantic.decls;
import :semantic.template_resolver.instantiator;
import :semantic.types;

namespace clice::types {

namespace {

/// The arguments a call passing `count` gives `FD`: a member-syntax call
/// does not spell the explicit object argument (`s.foo(1)` with
/// `foo(this S&, int)`), but the declaration counts it.
unsigned passed(const clang::FunctionDecl* FD, unsigned count, bool member_call) {
    if(auto method = llvm::dyn_cast<clang::CXXMethodDecl>(FD);
       member_call && method && method->isExplicitObjectMemberFunction()) {
        return count + 1;
    }
    return count;
}

/// Does `FD` take as many as `count` arguments? C-style variadics and
/// parameter packs lift the maximum.
bool takes(const clang::FunctionDecl* FD, unsigned count) {
    if(count <= FD->getNumParams() || FD->isVariadic()) {
        return true;
    }
    return ranges::any_of(FD->parameters(),
                          [](const clang::ParmVarDecl* param) { return param->isParameterPack(); });
}

/// Can `FD` accept a call with `count` arguments? Default arguments
/// lower the minimum.
bool arity_viable(const clang::FunctionDecl* FD, unsigned count, bool member_call) {
    count = passed(FD, count, member_call);
    return count >= FD->getMinRequiredArguments() && takes(FD, count);
}

/// Whether every one of `arguments`, resolved, may initialize its
/// parameter of `FD`: none certain to fail (never_initializes), matched by
/// position up to a parameter pack. An argument clang already typed is
/// checked as written instead (accepts), where a null pointer constant, a
/// string literal or a braced list shows.
bool may_take(const clang::FunctionDecl* FD,
              llvm::ArrayRef<CallArgument> arguments,
              bool member_call) {
    auto parameters = FD->parameters().drop_front(passed(FD, 0, member_call));
    for(auto [parameter, argument]: views::zip(parameters, arguments)) {
        if(parameter->isParameterPack()) {
            break;
        }
        if(argument.expr && (!argument.expr->isTypeDependent() ||
                             llvm::isa<clang::InitListExpr>(argument.expr->IgnoreParens()))) {
            continue;
        }
        if(never_initializes(FD->getASTContext(),
                             argument.type.getNonReferenceType(),
                             argument.lvalue,
                             parameter->getType())) {
            return false;
        }
    }
    return true;
}

/// Whether a call naming no template arguments leaves a parameter of
/// `FTD` unbound: none of its function parameters deduces it, and it has
/// no default.
bool leaves_undeduced(clang::ASTContext& context, const clang::FunctionTemplateDecl* FTD) {
    llvm::SmallBitVector deduced;
    clang::Sema::MarkDeducedTemplateParameters(context, FTD, deduced);
    for(auto [index, param]: views::enumerate(*FTD->getTemplateParameters())) {
        if(deduced[index] || param->isTemplateParameterPack()) {
            continue;
        }
        if(auto* type = llvm::dyn_cast<clang::TemplateTypeParmDecl>(param)) {
            if(!type->hasDefaultArgument()) {
                return true;
            }
        } else if(auto* value = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(param)) {
            if(!value->hasDefaultArgument()) {
                return true;
            }
        } else if(!llvm::cast<clang::TemplateTemplateParmDecl>(param)->hasDefaultArgument()) {
            return true;
        }
    }
    return false;
}

/// Whether an argument expands a pack (`f(xs...)`), which may instantiate
/// to any number of arguments: fixed-arity filtering would remove viable
/// overloads.
bool expands_pack(llvm::ArrayRef<const clang::Expr*> arguments) {
    return ranges::any_of(arguments, llvm::IsaPred<clang::PackExpansionExpr>);
}

/// Drop the function overloads `viable` rejects. Non-function candidates
/// (e.g. a callable object's variable) stay: arity says nothing about
/// them.
void drop_unviable(llvm::SmallVectorImpl<const clang::NamedDecl*>& candidates,
                   llvm::function_ref<bool(const clang::FunctionDecl*)> viable) {
    auto removed = ranges::remove_if(candidates, [&](const clang::NamedDecl* decl) {
        auto FD = as_function(decl);
        return FD && !viable(FD);
    });
    candidates.erase(removed.begin(), removed.end());
}

/// The namespaces and classes argument-dependent lookup associates with
/// the types of a call's arguments ([basic.lookup.argdep]).
struct Associated {
    llvm::SmallSetVector<const clang::DeclContext*, 4> namespaces;

    llvm::SmallPtrSet<const clang::CXXRecordDecl*, 4> classes;

    /// The classes whose bases and arguments are added: a class enclosing
    /// another is associated without them, until an argument names it.
    llvm::SmallPtrSet<const clang::CXXRecordDecl*, 4> visited;

    /// Specializations clang has not instantiated, which hold neither the
    /// friends nor the bases their pattern declares.
    llvm::SmallVector<const clang::ClassTemplateSpecializationDecl*, 2> uninstantiated;

    /// The innermost namespace enclosing `decl`, and each enclosing it
    /// through inline ones: lookup there finds what the inline ones hold.
    void enclosing(const clang::Decl* decl) {
        const auto* scope = decl->getDeclContext()->getEnclosingNamespaceContext();
        namespaces.insert(scope->getPrimaryContext());
        while(const auto* inline_scope = llvm::dyn_cast<clang::NamespaceDecl>(scope)) {
            if(!inline_scope->isInline()) {
                break;
            }
            scope = inline_scope->getParent()->getEnclosingNamespaceContext();
            namespaces.insert(scope->getPrimaryContext());
        }
    }

    void add(const clang::CXXRecordDecl* record) {
        record = record->getDefinition() ? record->getDefinition() : record;
        if(!visited.insert(record->getCanonicalDecl()).second) {
            return;
        }
        classes.insert(record->getCanonicalDecl());
        enclosing(record);
        if(const auto* outer = llvm::dyn_cast<clang::CXXRecordDecl>(record->getDeclContext())) {
            classes.insert(outer->getCanonicalDecl());
        }
        if(record->hasDefinition()) {
            for(const auto& base: record->bases()) {
                add(base.getType());
            }
        }
        if(const auto* specialization =
               llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record)) {
            if(!record->hasDefinition() && !specialization->isExplicitSpecialization()) {
                uninstantiated.push_back(specialization);
            }
            for(const auto& argument: specialization->getTemplateArgs().asArray()) {
                add(argument);
            }
        }
    }

    void add(const clang::TemplateArgument& argument) {
        switch(argument.getKind()) {
            case clang::TemplateArgument::Type: add(argument.getAsType()); break;
            case clang::TemplateArgument::Template: {
                if(const auto* decl = argument.getAsTemplate().getAsTemplateDecl()) {
                    enclosing(decl);
                    if(const auto* outer =
                           llvm::dyn_cast<clang::CXXRecordDecl>(decl->getDeclContext())) {
                        classes.insert(outer->getCanonicalDecl());
                    }
                }
                break;
            }
            case clang::TemplateArgument::Pack: {
                for(const auto& element: argument.pack_elements()) {
                    add(element);
                }
                break;
            }
            default: break;
        }
    }

    void add(clang::QualType type) {
        type = type.getCanonicalType().getNonReferenceType();
        const auto* T = type.getTypePtr();
        if(const auto* pointer = T->getAs<clang::PointerType>()) {
            add(pointer->getPointeeType());
        } else if(const auto* array = llvm::dyn_cast<clang::ArrayType>(T)) {
            add(array->getElementType());
        } else if(const auto* member = llvm::dyn_cast<clang::MemberPointerType>(T)) {
            add(member->getPointeeType());
            if(const auto* owner = member->getMostRecentCXXRecordDecl()) {
                add(owner);
            }
        } else if(const auto* function = llvm::dyn_cast<clang::FunctionProtoType>(T)) {
            add(function->getReturnType());
            for(auto parameter: function->getParamTypes()) {
                add(parameter);
            }
        } else if(const auto* record = T->getAsCXXRecordDecl()) {
            add(record);
        } else if(const auto* enumeration = T->getAs<clang::EnumType>()) {
            const auto* decl = enumeration->getDecl();
            enclosing(decl);
            if(const auto* outer = llvm::dyn_cast<clang::CXXRecordDecl>(decl->getDeclContext())) {
                classes.insert(outer->getCanonicalDecl());
            }
        }
    }

    /// A friend declared only in a class is visible to the lookup through
    /// that class alone.
    bool visible(const clang::FunctionDecl* function) const {
        for(const clang::FunctionDecl* redecl: function->redecls()) {
            if(redecl->getFriendObjectKind() == clang::Decl::FOK_None) {
                return true;
            }
            const auto* befriending =
                llvm::dyn_cast<clang::CXXRecordDecl>(redecl->getLexicalDeclContext());
            if(befriending && classes.contains(befriending->getCanonicalDecl())) {
                return true;
            }
        }
        return false;
    }
};

/// Whether instantiating a class from one of `patterns` may befriend a
/// function named `name` or give it bases.
bool instantiation_adds(llvm::ArrayRef<const clang::CXXRecordDecl*> patterns,
                        clang::DeclarationName name) {
    for(const clang::CXXRecordDecl* pattern: patterns) {
        const auto* definition = pattern->getDefinition();
        if(!definition) {
            continue;
        }
        if(definition->getNumBases() != 0) {
            return true;
        }
        for(const clang::FriendDecl* befriending: definition->friends()) {
            const auto* befriended = befriending->getFriendDecl();
            if(befriended && befriended->getDeclName() == name) {
                return true;
            }
        }
    }
    return false;
}

struct ObjectRanker {
    clang::ASTContext& context;

    unsigned quals;

    bool rvalue;

    const static clang::CXXMethodDecl* method_of(const clang::NamedDecl* decl) {
        auto* method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(as_function(decl));
        return method && method->isImplicitObjectMemberFunction() ? method : nullptr;
    }

    bool alike(const clang::CXXMethodDecl* lhs, const clang::CXXMethodDecl* rhs) const {
        if(!lhs->getDescribedFunctionTemplate() != !rhs->getDescribedFunctionTemplate()) {
            return false;
        }
        auto left = lhs->parameters();
        auto right = rhs->parameters();
        if(left.size() != right.size()) {
            return false;
        }
        for(auto [l, r]: views::zip(left, right)) {
            if(!context.hasSameType(l->getType(), r->getType())) {
                return false;
            }
        }
        return true;
    }

    /// How well the method binds the object, lower better; -1 when it
    /// cannot.
    int rank(const clang::CXXMethodDecl* method) const {
        auto method_quals = method->getMethodQualifiers().getCVRQualifiers();
        auto ref = method->getRefQualifier();
        if((method_quals & quals) != quals ||
           (rvalue ? ref == clang::RQ_LValue && !(method_quals & clang::Qualifiers::Const)
                   : ref == clang::RQ_RValue)) {
            return -1;
        }
        return std::popcount(method_quals & ~quals) * 2 +
               (rvalue && ref == clang::RQ_LValue ? 1 : 0);
    }

    bool outranked(const clang::NamedDecl* decl,
                   llvm::ArrayRef<const clang::NamedDecl*> candidates,
                   bool bindable) const {
        auto* method = method_of(decl);
        if(!method) {
            return false;
        }
        auto score = rank(method);
        bool siblings = false;
        for(auto* other: candidates) {
            auto* sibling = method_of(other);
            if(!sibling || sibling == method || !alike(method, sibling)) {
                continue;
            }
            siblings = true;
            if(auto other_score = rank(sibling); other_score >= 0 && other_score < score) {
                return true;
            }
        }
        return score < 0 && (bindable || siblings);
    }

    void select(llvm::SmallVectorImpl<const clang::NamedDecl*>& candidates) const {
        bool bindable = false;
        for(const auto* decl: candidates) {
            if(auto* method = method_of(decl); method && rank(method) >= 0) {
                bindable = true;
                break;
            }
        }
        llvm::SmallVector<const clang::NamedDecl*, 4> kept;
        for(auto* candidate: candidates) {
            if(!outranked(candidate, candidates, bindable)) {
                kept.push_back(candidate);
            }
        }
        candidates.assign(kept.begin(), kept.end());
    }
};

}  // namespace

struct PseudoInstantiator::ExactMatcher {
    /// How an argument converts to its parameter at the rank of an exact
    /// match ([over.ics.rank]).
    struct Conversion {
        /// Binds a reference rather than initializing a value.
        bool binds = false;

        /// Adds qualifiers to what the reference binds or the pointer points
        /// to.
        bool qualifies = false;
    };

    using Ranks = llvm::SmallVector<Conversion, 4>;

    struct Candidate {
        const clang::NamedDecl* decl;
        Ranks ranks;
    };

    PseudoInstantiator& instantiator;

    llvm::ArrayRef<CallArgument> arguments;

    bool member_call;

    bool waits = false;

    /// Those an argument cannot initialize their parameter with once
    /// deduction made it concrete (`const U&&` takes no lvalue), whose
    /// constraints fail, or a parameter of which nothing deduces.
    llvm::SmallPtrSet<const clang::NamedDecl*, 4> unviable;

    static std::optional<Conversion> qualified_conversion(clang::QualType to,
                                                          clang::QualType from,
                                                          bool binds) {
        if((from.getCVRQualifiers() & ~to.getCVRQualifiers()) != 0) {
            return std::nullopt;
        }
        return Conversion{.binds = binds,
                          .qualifies = to.getCVRQualifiers() != from.getCVRQualifiers()};
    }

    /// None when the argument needs more than an exact match.
    std::optional<Conversion> rank(clang::QualType parameter, clang::QualType type) const {
        auto& context = instantiator.context;
        auto target = parameter.getNonReferenceType();
        if(parameter->isReferenceType()) {
            return context.hasSameUnqualifiedType(target, type)
                       ? qualified_conversion(target, type, true)
                       : std::nullopt;
        }
        if(context.hasSameUnqualifiedType(target, type)) {
            return Conversion{};
        }
        auto decayed = context.getAdjustedParameterType(type);
        if(target->isPointerType() && decayed->isPointerType() &&
           context.hasSameUnqualifiedType(target->getPointeeType(), decayed->getPointeeType())) {
            return qualified_conversion(target->getPointeeType(), decayed->getPointeeType(), false);
        }
        return context.hasSameUnqualifiedType(target, decayed) ? std::optional(Conversion{})
                                                               : std::nullopt;
    }

    /// Below zero when the first converts the argument better: a pointer's
    /// qualification conversion loses to none, and of two references the
    /// one adding qualifiers loses. The rest are indistinguishable.
    static int compare(const Conversion& lhs, const Conversion& rhs) {
        bool lhs_pointer_quals = !lhs.binds && lhs.qualifies;
        bool rhs_pointer_quals = !rhs.binds && rhs.qualifies;
        if(lhs_pointer_quals != rhs_pointer_quals) {
            return lhs_pointer_quals ? 1 : -1;
        }
        if(lhs.binds && rhs.binds && lhs.qualifies != rhs.qualifies) {
            return lhs.qualifies ? 1 : -1;
        }
        return 0;
    }

    /// One no worse for any argument is better when it is better for some,
    /// or when it is no template specialization and the other is.
    static bool better(const Candidate& lhs, const Candidate& rhs) {
        bool some = false;
        for(auto [left, right]: views::zip(lhs.ranks, rhs.ranks)) {
            auto order = compare(left, right);
            if(order > 0) {
                return false;
            }
            some |= order < 0;
        }
        bool lhs_specialized = as_function(lhs.decl)->getDescribedFunctionTemplate() != nullptr;
        bool rhs_specialized = as_function(rhs.decl)->getDescribedFunctionTemplate() != nullptr;
        return some || (!lhs_specialized && rhs_specialized);
    }

    bool deduce_template(const clang::NamedDecl* decl,
                         clang::FunctionTemplateDecl* FTD,
                         const clang::FunctionDecl* FD) {
        if(leaves_undeduced(instantiator.context, FTD)) {
            unviable.insert(decl);
            return false;
        }
        /// Deduction from the call does not take an explicit object.
        if(auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(FD);
           method && method->isExplicitObjectMemberFunction()) {
            waits = true;
            return false;
        }
        auto deduced = instantiator.deduce_call(FTD, FD, arguments);
        if(deduced.empty()) {
            return false;
        }
        auto* params = FTD->getTemplateParameters();
        instantiator.stack.push(FTD, params, deduced);
        /// One still naming a parameter deduction left free reads its
        /// default where the template's frame holds it.
        auto cannot_form = [this, params](clang::QualType type) {
            return mentions_parameters(type, params) ? instantiator.member_absent(type)
                                                     : instantiator.unformable(type);
        };
        /// A default deduction leaves decides whether the template is a
        /// candidate (`class = typename U::type`, `enable_if_t<B, int> =
        /// 0`): one that cannot form drops it, one not known to form
        /// leaves the set as it is.
        for(auto [index, param]: views::enumerate(*params)) {
            if(static_cast<std::size_t>(index) < deduced.size() && !deduced[index].isNull()) {
                continue;
            }
            clang::QualType type;
            if(auto* TTPD = llvm::dyn_cast<clang::TemplateTypeParmDecl>(param);
               TTPD && TTPD->hasDefaultArgument()) {
                type = TTPD->getDefaultArgument().getArgument().getAsType();
            } else if(auto* NTTPD = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(param);
                      NTTPD && NTTPD->hasDefaultArgument()) {
                type = NTTPD->getType();
            }
            if(type.isNull()) {
                continue;
            }
            type = instantiator.substitute(type);
            if(cannot_form(type)) {
                unviable.insert(decl);
                return false;
            }
            if(instantiator.resolve(type)->isDependentType()) {
                waits = true;
                return false;
            }
        }
        /// So do the return type and the type of a parameter the call
        /// leaves out (`enable_if_t<B, R>`, `typename U::type* =
        /// nullptr`), when one cannot form.
        llvm::SmallVector<clang::QualType, 4> formed = {FD->getReturnType()};
        auto skipped = std::min<std::size_t>(FD->getNumParams(),
                                             passed(FD, 0, member_call) + arguments.size());
        for(auto* parameter: FD->parameters().drop_front(skipped)) {
            if(!parameter->isParameterPack()) {
                formed.push_back(parameter->getType());
            }
        }
        for(auto type: formed) {
            if(mentions_parameters(type, params) && cannot_form(instantiator.substitute(type))) {
                unviable.insert(decl);
                return false;
            }
        }
        return true;
    }

    /// How `decl` converts each argument at the rank of an exact match;
    /// none when one needs more or that waits for instantiation, which
    /// `waits` tells. A function template's parameters are read with what
    /// deduction gives them; an argument the C-style ellipsis takes is the
    /// worst match there is.
    std::optional<Ranks> match(const clang::NamedDecl* decl) {
        auto* FD = as_function(decl);
        if(!FD) {
            waits = true;
            return std::nullopt;
        }
        /// A member defined out of line is written in its own template
        /// parameters, its declaration in the class in the class's.
        FD = FD->getCanonicalDecl();
        auto frames = instantiator.stack.size();
        auto read = llvm::make_scope_exit([&] { instantiator.stack.truncate(frames); });
        llvm::SmallVector<clang::AssociatedConstraint, 2> constraints;
        if(auto* FTD = FD->getDescribedFunctionTemplate()) {
            if(!deduce_template(decl, FTD, FD)) {
                return std::nullopt;
            }
            FTD->getAssociatedConstraints(constraints);
        } else {
            FD->getAssociatedConstraints(constraints);
        }
        /// Its constraints decide whether it is a candidate at all: one
        /// that fails drops it, one not decided leaves the set as it is.
        for(auto& constraint: constraints) {
            auto satisfied = instantiator.evaluate(constraint.ConstraintExpr);
            if(!satisfied) {
                waits = true;
                return std::nullopt;
            }
            if(satisfied->isZero()) {
                unviable.insert(decl);
                return std::nullopt;
            }
        }
        Ranks ranks;
        auto parameters = FD->parameters().drop_front(passed(FD, 0, member_call));
        for(auto [index, argument]: views::enumerate(arguments)) {
            if(static_cast<std::size_t>(index) >= parameters.size()) {
                return std::nullopt;
            }
            auto* parameter = parameters[index];
            if(parameter->isParameterPack()) {
                /// One last takes every argument left, each initializing
                /// what substitution makes of its element.
                auto elements =
                    parameter == parameters.back()
                        ? instantiator.expand_pack_pattern(parameter->getType()
                                                               ->castAs<clang::PackExpansionType>()
                                                               ->getPattern(),
                                                           Policy::Substitute)
                        : std::nullopt;
                auto rest = arguments.drop_front(index);
                if(!elements || elements->size() != rest.size()) {
                    break;
                }
                for(auto [element, taking]: views::zip(*elements, rest)) {
                    auto taken = rank(element.getAsType(), taking.type);
                    if(!taken) {
                        return std::nullopt;
                    }
                    ranks.push_back(*taken);
                }
                break;
            }
            auto type = instantiator.substitute(parameter->getType());
            if(type.isNull() || type->isDependentType()) {
                waits = true;
                return std::nullopt;
            }
            /// An argument clang typed is checked as written, where a null
            /// pointer constant or a braced list shows.
            if(argument.expr && !argument.expr->isTypeDependent()
                   ? never_initializes(instantiator.context, *argument.expr, type)
                   : never_initializes(instantiator.context,
                                       argument.type,
                                       argument.lvalue,
                                       type)) {
                unviable.insert(decl);
                return std::nullopt;
            }
            auto taken = rank(type, argument.type);
            if(!taken) {
                return std::nullopt;
            }
            ranks.push_back(*taken);
        }
        ranks.resize(arguments.size());
        return ranks;
    }

    void prefer(llvm::SmallVectorImpl<const clang::NamedDecl*>& candidates) {
        llvm::SmallVector<Candidate, 4> exacts;
        for(auto* candidate: candidates) {
            if(auto taken = match(candidate)) {
                exacts.push_back({candidate, std::move(*taken)});
            }
        }
        llvm::erase_if(candidates,
                       [&](const clang::NamedDecl* decl) { return unviable.contains(decl); });
        if(waits) {
            return;
        }
        llvm::SmallVector<const clang::NamedDecl*, 4> best;
        for(auto& candidate: exacts) {
            if(ranges::none_of(exacts,
                               [&](const Candidate& other) { return better(other, candidate); })) {
                best.push_back(candidate.decl);
            }
        }
        if(best.size() == 1) {
            candidates.assign({best.front()});
        }
    }
};

std::optional<llvm::SmallVector<const clang::NamedDecl*, 4>>
    PseudoInstantiator::argument_dependent_lookup(clang::DeclarationName name,
                                                  llvm::ArrayRef<CallArgument> arguments) {
    Associated associated;
    for(auto& argument: arguments) {
        if(argument.type.isNull() || argument.type->isDependentType()) {
            return std::nullopt;
        }
        associated.add(argument.type);
    }
    for(const auto* specialization: associated.uninstantiated) {
        auto* CTD = specialization->getSpecializedTemplate();
        auto partials = seen_partials(CTD);
        llvm::SmallVector<const clang::CXXRecordDecl*, 4> patterns(partials.begin(),
                                                                   partials.end());
        patterns.push_back(CTD->getTemplatedDecl());
        if(instantiation_adds(patterns, name)) {
            return std::nullopt;
        }
    }

    llvm::SmallVector<const clang::NamedDecl*, 4> found;
    llvm::SmallPtrSet<const clang::Decl*, 8> listed;
    for(const auto* scope: associated.namespaces) {
        for(auto* decl: scope->lookup(name)) {
            const auto* function = as_function(decl);
            if(function && associated.visible(function) &&
               arity_viable(function, arguments.size(), /*member_call=*/false) &&
               may_take(function, arguments, /*member_call=*/false) &&
               listed.insert(decl->getCanonicalDecl()).second) {
                found.push_back(decl);
            }
        }
    }
    drop_unseen(found);
    return found;
}

void drop_by_arity(llvm::SmallVectorImpl<const clang::NamedDecl*>& candidates,
                   unsigned count,
                   bool member_call) {
    drop_unviable(candidates, [&](const clang::FunctionDecl* FD) {
        return arity_viable(FD, count, member_call);
    });
}

bool PseudoInstantiator::accepts(const clang::FunctionDecl* FD,
                                 llvm::ArrayRef<const clang::Expr*> arguments,
                                 bool member_call) {
    if(FD->isInvalidDecl()) {
        return true;
    }
    unsigned offset = 0;
    if(auto method = llvm::dyn_cast<clang::CXXMethodDecl>(FD);
       method && method->isExplicitObjectMemberFunction()) {
        if(!member_call) {
            return true;
        }
        offset = 1;
    }
    for(unsigned index = 0; index < arguments.size(); index += 1) {
        auto argument = arguments[index];
        if(llvm::isa<clang::PackExpansionExpr>(argument) || index + offset >= FD->getNumParams()) {
            break;
        }
        auto param = FD->getParamDecl(index + offset);
        if(param->isParameterPack()) {
            break;
        }
        if(never_initializes(context, *argument, param->getType())) {
            return false;
        }
    }
    return true;
}

void PseudoInstantiator::prefer_exact(llvm::SmallVectorImpl<const clang::NamedDecl*>& candidates,
                                      llvm::ArrayRef<CallArgument> arguments,
                                      bool member_call) {
    if(candidates.size() < 2) {
        return;
    }
    ExactMatcher{
        .instantiator = *this,
        .arguments = arguments,
        .member_call = member_call,
    }
        .prefer(candidates);
}

bool PseudoInstantiator::member_absent(clang::QualType type) {
    return member_absent(type, 0) || member_absent(type.getCanonicalType(), 0);
}

bool PseudoInstantiator::unformable(clang::QualType type) {
    return kept_step(cache.unformable, type.getAsOpaquePtr(), [&] { return member_absent(type); });
}

void
    PseudoInstantiator::select_by_object(llvm::SmallVectorImpl<const clang::NamedDecl*>& candidates,
                                         clang::QualType object,
                                         bool rvalue) {
    if(object.isNull() || candidates.size() < 2) {
        return;
    }
    ObjectRanker{
        .context = context,
        .quals = resolve_object(object).getCVRQualifiers(),
        .rvalue = rvalue,
    }
        .select(candidates);
}

llvm::SmallVector<const clang::NamedDecl*, 4>
    PseudoInstantiator::overloads(const clang::OverloadExpr* expr) {
    llvm::SmallVector<const clang::NamedDecl*, 4> found(expr->decls_begin(), expr->decls_end());
    if(llvm::isa<clang::UnresolvedLookupExpr>(expr)) {
        drop_unseen(found);
    }
    return found;
}

Callees PseudoInstantiator::call_candidates(const clang::CallExpr* expr) {
    if(auto* callee = llvm::dyn_cast_or_null<clang::NamedDecl>(expr->getCalleeDecl())) {
        return {.candidates = {callee}};
    }
    if(llvm::isa<clang::CXXOperatorCallExpr>(expr)) {
        return {};
    }
    return kept_step(cache.calls, expr, [&] {
        llvm::ArrayRef<const clang::Expr*> arguments(expr->getArgs(), expr->getNumArgs());
        bool pack = expands_pack(arguments);
        auto callees =
            callee_candidates(expr->getCallee(),
                              arguments,
                              [&](const clang::FunctionDecl* FD, bool member) {
                                  return (pack || arity_viable(FD, arguments.size(), member)) &&
                                         accepts(FD, arguments, member);
                              });
        /// Deduction here leaves explicit template arguments out.
        auto* callee = expr->getCallee()->IgnoreParenImpCasts();
        if(callees.arguments && decls::explicit_template_arguments(callee).empty()) {
            bool member =
                llvm::isa<clang::UnresolvedMemberExpr, clang::CXXDependentScopeMemberExpr>(callee);
            prefer_exact(callees.candidates, *callees.arguments, member);
        }
        return callees;
    });
}

llvm::SmallVector<const clang::NamedDecl*, 4>
    PseudoInstantiator::written_call_candidates(const clang::Expr* callee,
                                                llvm::ArrayRef<const clang::Expr*> written) {
    bool pack = expands_pack(written);
    return callee_candidates(callee,
                             written,
                             [&](const clang::FunctionDecl* FD, bool member) {
                                 return written.empty() || pack ||
                                        takes(FD, passed(FD, written.size() + 1, member));
                             })
        .candidates;
}

Callees PseudoInstantiator::callee_candidates(
    const clang::Expr* callee,
    llvm::ArrayRef<const clang::Expr*> arguments,
    llvm::function_ref<bool(const clang::FunctionDecl*, bool)> viable) {
    Callees callees;
    auto& candidates = callees.candidates;
    callee = callee->IgnoreParenImpCasts();
    bool member_call =
        llvm::isa<clang::UnresolvedMemberExpr, clang::CXXDependentScopeMemberExpr>(callee);
    /// Resolved before a lookup leaves the frames of the callee's class on
    /// the stack.
    callees.arguments = call_arguments(arguments);
    clang::QualType object;
    bool rvalue_object = false;
    if(auto OE = llvm::dyn_cast<clang::OverloadExpr>(callee)) {
        candidates.append(OE->decls_begin(), OE->decls_end());
        if(auto UME = llvm::dyn_cast<clang::UnresolvedMemberExpr>(OE)) {
            object = member_object(UME->getBaseType(), UME->isArrow());
            rvalue_object = !UME->isArrow() && !UME->isImplicitAccess() && rvalue(UME->getBase());
            /// Clang leaves a using-declaration naming a member of a
            /// dependent base out of the set it found.
            if(auto* naming = UME->getNamingClass()) {
                for(auto* decl: naming->lookup(UME->getName())) {
                    if(llvm::isa<clang::UnresolvedUsingValueDecl>(decl)) {
                        candidates.push_back(decl);
                    }
                }
            }
        } else {
            drop_unseen(candidates);
        }
        /// Argument-dependent lookup adds what instantiation finds for the
        /// arguments' types; while one of them stays dependent the visible
        /// overloads are all there is to tell, and the call may call more.
        if(auto* ULE = llvm::dyn_cast<clang::UnresolvedLookupExpr>(OE);
           ULE && ULE->requiresADL() && !arguments.empty()) {
            std::optional<llvm::SmallVector<const clang::NamedDecl*, 4>> found;
            if(callees.arguments) {
                found = argument_dependent_lookup(ULE->getName(), *callees.arguments);
            }
            if(found) {
                candidates.append(found->begin(), found->end());
            } else {
                callees.complete = false;
            }
        }
    } else if(auto DSME = llvm::dyn_cast<clang::CXXDependentScopeMemberExpr>(callee)) {
        auto base = DSME->isImplicitAccess() ? Operand{.type = DSME->getBaseType(), .rvalue = false}
                                             : operand(DSME->getBase());
        object = member_object(base.type, DSME->isArrow());
        rvalue_object = !DSME->isArrow() && base.rvalue;
        auto members = lookup_member(object, DSME->getMember());
        candidates.append(members.begin(), members.end());
    } else if(auto DSDRE = llvm::dyn_cast<clang::DependentScopeDeclRefExpr>(callee)) {
        auto members = lookup(DSDRE->getQualifier(), DSDRE->getDeclName());
        candidates.append(members.begin(), members.end());
    }

    /// A using-declaration naming a member of a dependent base stands for
    /// what it names there, beside the class's own overloads.
    llvm::SmallVector<const clang::NamedDecl*, 4> named;
    llvm::DenseMap<const clang::Decl*, const clang::Decl*> reached_through;
    auto add = [&named, &reached_through, &callees](const clang::NamedDecl* decl,
                                                    const clang::Decl* used) {
        auto [found, added] = reached_through.try_emplace(decl->getCanonicalDecl(), used);
        if(added) {
            named.push_back(decl);
        } else if(used && found->second && found->second != used) {
            /// One declaration through two specializations of its class
            /// (`using Base<T>::get; using Base<T*>::get;`): the frames of
            /// the two lookups are not kept apart.
            callees.complete = false;
        }
    };
    for(auto* candidate: candidates) {
        if(auto* used = llvm::dyn_cast<clang::UnresolvedUsingValueDecl>(candidate)) {
            for(auto* decl: lookup(used->getQualifier(), used->getDeclName())) {
                add(decl, used->getCanonicalDecl());
            }
        } else {
            add(candidate, nullptr);
        }
    }
    candidates.assign(named.begin(), named.end());

    /// Explicit template arguments (`rows.template pick<int>()`) name the
    /// templates of the set alone.
    bool explicit_arguments = false;
    if(auto* OE = llvm::dyn_cast<clang::OverloadExpr>(callee)) {
        explicit_arguments = OE->hasExplicitTemplateArgs();
    } else if(auto* DSME = llvm::dyn_cast<clang::CXXDependentScopeMemberExpr>(callee)) {
        explicit_arguments = DSME->hasExplicitTemplateArgs();
    } else if(auto* DSDRE = llvm::dyn_cast<clang::DependentScopeDeclRefExpr>(callee)) {
        explicit_arguments = DSDRE->hasExplicitTemplateArgs();
    }
    drop_unviable(candidates, [&](const clang::FunctionDecl* FD) {
        return (!explicit_arguments || FD->getDescribedFunctionTemplate()) &&
               viable(FD, member_call) &&
               (!callees.arguments || may_take(FD, *callees.arguments, member_call));
    });
    select_by_object(candidates, object, rvalue_object);
    return callees;
}

}  // namespace clice::types
