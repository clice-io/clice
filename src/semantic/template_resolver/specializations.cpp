module clice;

import :semantic.template_resolver.deduction;
import :semantic.template_resolver.instantiator;

namespace clice::types {

llvm::SmallVector<clang::TemplateArgument, 4>
    canonical_arguments(clang::ASTContext& context,
                        const clang::TemplateParameterList* params,
                        llvm::ArrayRef<clang::TemplateArgument> arguments) {
    llvm::SmallVector<clang::TemplateArgument, 4> canonical;
    unsigned i = 0;
    if(params) {
        for(auto param: *params) {
            if(param->isTemplateParameterPack()) {
                if(arguments.size() - i == 1 &&
                   arguments[i].getKind() == clang::TemplateArgument::Pack) {
                    /// Already grouped by deduction.
                    canonical.emplace_back(context.getCanonicalTemplateArgument(arguments[i]));
                    i += 1;
                } else {
                    llvm::SmallVector<clang::TemplateArgument, 4> pack;
                    for(; i < arguments.size(); i += 1) {
                        pack.emplace_back(context.getCanonicalTemplateArgument(arguments[i]));
                    }
                    canonical.emplace_back(clang::TemplateArgument::CreatePackCopy(context, pack));
                }
                break;
            }
            if(i >= arguments.size()) {
                break;
            }
            canonical.emplace_back(context.getCanonicalTemplateArgument(arguments[i]));
            i += 1;
        }
    }
    for(; i < arguments.size(); i += 1) {
        canonical.emplace_back(context.getCanonicalTemplateArgument(arguments[i]));
    }
    return canonical;
}

clang::QualType PseudoInstantiator::make_specialization(clang::TemplateName name,
                                                        TemplateArguments arguments) {
    /// A template template parameter can be bound to a dependent template
    /// name (libc++ binds `_Alloc::template rebind` this way). A
    /// TemplateSpecializationType cannot carry those (clang asserts);
    /// rebuild the dependent form with the substituted arguments instead.
    if(name.getAsDependentTemplateName()) {
        return context.getTemplateSpecializationType(clang::ElaboratedTypeKeyword::None,
                                                     name,
                                                     arguments,
                                                     /*CanonicalArgs=*/{});
    }

    /// A head bound through a template template parameter may carry an
    /// argument list the parameters cannot accept — too few (defaulted
    /// trailing parameters must be filled or the canonical list never
    /// compares equal to a parsed `target<X>`) or too many (rebuilding
    /// would fabricate an invalid specialization; degrade instead).
    llvm::SmallVector<clang::TemplateArgument, 4> full;
    clang::TemplateParameterList* params = nullptr;
    if(auto TD = name.getAsTemplateDecl()) {
        params = TD->getTemplateParameters();
        if(!fill_defaults(TD, arguments, full)) {
            return clang::QualType();
        }
        arguments = full;
    }

    auto canonical = canonical_arguments(context, params, arguments);

    /// Fully concrete results should compare equal to the same type
    /// written in source, whose canonical form is the specialization
    /// decl's record type. findSpecialization is a read-only registry
    /// query — if the TU never named this specialization, we keep the
    /// bare canonical TST rather than fabricating a declaration.
    clang::QualType underlying;
    bool concrete = ranges::none_of(canonical, [](const clang::TemplateArgument& arg) {
        return arg.isDependent();
    });
    if(concrete) {
        if(auto CTD = llvm::dyn_cast_or_null<clang::ClassTemplateDecl>(name.getAsTemplateDecl())) {
            void* pos = nullptr;
            if(auto CTSD = CTD->findSpecialization(canonical, pos)) {
                underlying = context.getCanonicalTagType(CTSD);
            }
        }
    }

    /// An alias specialization must carry its aliased type unless the
    /// arguments still hold unexpanded packs (clang asserts on this).
    /// This arises when a template template parameter got substituted
    /// with an alias template: the head is ours, so the aliasing is ours
    /// to compute. Failure degrades to an unrewritten (null) result.
    if(auto TATD = llvm::dyn_cast_or_null<clang::TypeAliasTemplateDecl>(name.getAsTemplateDecl())) {
        bool expansions = ranges::any_of(canonical, [](const clang::TemplateArgument& arg) {
            return arg.isPackExpansion();
        });
        if(!expansions) {
            clang::QualType aliased;
            if(deduce_template_arguments(TATD, arguments) != Deduction::Failed) {
                aliased = substitute(TATD->getTemplatedDecl()->getUnderlyingType());
                stack.pop();
            }
            if(aliased.isNull()) {
                return clang::QualType();
            }
            return context.getTemplateSpecializationType(clang::ElaboratedTypeKeyword::None,
                                                         name,
                                                         arguments,
                                                         canonical,
                                                         aliased);
        }
    }

    return context.getTemplateSpecializationType(clang::ElaboratedTypeKeyword::None,
                                                 name,
                                                 arguments,
                                                 canonical,
                                                 underlying);
}

clang::QualType PseudoInstantiator::rewrite_template(const clang::TemplateSpecializationType* TST,
                                                     Policy policy) {
    /// Alias specializations carry the substituted underlying type as
    /// sugar; expanding it is substitution, not lookup, so it is safe
    /// under both policies.
    if(TST->isTypeAlias()) {
        return rewrite(TST->desugar(), policy);
    }

    /// A bound template template parameter in the head is substituted
    /// with its deduced template, e.g. `TT<U, Ts...>` after matching
    /// `replace_first<TT<T, Ts...>, U>` against `box<X>`.
    auto name = TST->getTemplateName();
    bool head_changed = false;
    if(auto TTP =
           llvm::dyn_cast_or_null<clang::TemplateTemplateParmDecl>(name.getAsTemplateDecl())) {
        if(auto* bound = bound_argument(TTP, TTP->getDepth(), TTP->getIndex());
           bound && bound->getKind() == clang::TemplateArgument::Template) {
            name = bound->getAsTemplate();
            head_changed = true;
        }
    }

    llvm::SmallVector<clang::TemplateArgument, 4> arguments;
    bool args_changed = rewrite_arguments(TST->template_arguments(), arguments, policy);
    if(!head_changed && !args_changed) {
        return clang::QualType();
    }

    return make_specialization(name, arguments);
}

bool PseudoInstantiator::rewrite_arguments(TemplateArguments arguments,
                                           llvm::SmallVectorImpl<clang::TemplateArgument>& out,
                                           Policy policy) {
    bool changed = false;

    for(auto& argument: arguments) {
        switch(argument.getKind()) {
            case clang::TemplateArgument::Type: {
                auto type = argument.getAsType();

                if(auto PET = type->getAs<clang::PackExpansionType>()) {
                    auto pattern = PET->getPattern();
                    if(auto TTPT = pattern->getAs<clang::TemplateTypeParmType>()) {
                        auto* bound =
                            bound_argument(TTPT->getDecl(), TTPT->getDepth(), TTPT->getIndex());
                        if(bound && bound->getKind() == clang::TemplateArgument::Pack) {
                            out.append(bound->pack_begin(), bound->pack_end());
                            changed = true;
                            continue;
                        }
                    }

                    /// A pattern that merely contains bound packs
                    /// (`box<Us>...`) expands element-wise: rewrite it
                    /// once per element with every referenced pack
                    /// temporarily narrowed to its k-th element. Packs
                    /// expand in lockstep, so their lengths must agree.
                    if(auto expanded = expand_pack_pattern(pattern, policy)) {
                        out.append(expanded->begin(), expanded->end());
                        changed = true;
                        continue;
                    }

                    auto rewritten = rewrite(pattern, policy);
                    if(rewritten != pattern) {
                        changed = true;
                        if(rewritten->containsUnexpandedParameterPack()) {
                            rewritten =
                                context.getPackExpansionType(rewritten, PET->getNumExpansions());
                        }
                        out.emplace_back(rewritten);
                    } else {
                        out.push_back(argument);
                    }
                    continue;
                }

                auto rewritten = rewrite(type, policy);
                changed |= rewritten != type;
                out.emplace_back(rewritten);
                break;
            }

            case clang::TemplateArgument::Expression: {
                /// An expression pack expansion (`Ns...`) splices its
                /// bound pack, mirroring the type-pack path above.
                if(auto PEE = llvm::dyn_cast<clang::PackExpansionExpr>(argument.getAsExpr())) {
                    if(auto NTTP = referenced_nttp(PEE->getPattern())) {
                        auto* bound = bound_argument(NTTP, NTTP->getDepth(), NTTP->getIndex());
                        if(bound && bound->getKind() == clang::TemplateArgument::Pack) {
                            out.append(bound->pack_begin(), bound->pack_end());
                            changed = true;
                            continue;
                        }
                    }
                    if(PEE->getPattern()->getType()->isMetaInfoType()) {
                        auto start = out.size();
                        if(visit_expansion(PEE, [&](const clang::Expr* expr) {
                               auto value = fold_argument(expr, context.MetaInfoTy);
                               if(value.isNull()) {
                                   return false;
                               }
                               out.push_back(value);
                               return true;
                           })) {
                            changed = true;
                            continue;
                        }
                        out.truncate(start);
                    }
                }

                /// Substitute a bound non-type parameter at the argument
                /// level; expressions themselves are never rebuilt.
                /// A Pack binding is only usable inside a narrowed element
                /// rewrite (where the slot holds one element) — splicing
                /// it here as a single argument would be malformed.
                auto* expr = argument.getAsExpr();
                if(auto NTTP = referenced_nttp(expr)) {
                    auto* bound = bound_argument(NTTP, NTTP->getDepth(), NTTP->getIndex());
                    if(bound && !bound->isNull() &&
                       bound->getKind() != clang::TemplateArgument::Pack) {
                        out.push_back(*bound);
                        changed = true;
                        continue;
                    }
                }
                /// A compound expression (`value<N + 1>`) takes the value it
                /// folds to under the bindings; one that does not fold stays
                /// as written, unresolved downstream.
                if(expr->isValueDependent() && !expr->getType()->isDependentType()) {
                    if(auto value = fold_argument(expr, expr->getType()); !value.isNull()) {
                        out.emplace_back(value);
                        changed = true;
                        continue;
                    }
                }
                out.push_back(argument);
                break;
            }

            case clang::TemplateArgument::Template: {
                /// A template template parameter forwarded as an argument
                /// (`apply<TT, Us...>`) is substituted with its binding.
                if(auto TTP = llvm::dyn_cast_or_null<clang::TemplateTemplateParmDecl>(
                       argument.getAsTemplate().getAsTemplateDecl())) {
                    auto* bound = bound_argument(TTP, TTP->getDepth(), TTP->getIndex());
                    if(bound && bound->getKind() == clang::TemplateArgument::Template) {
                        out.push_back(*bound);
                        changed = true;
                        continue;
                    }
                }

                /// A dependent name (`apply<T::template tmpl>`) carries
                /// its qualifier inside the TemplateName; rewrite it so
                /// the frame's bindings do not go stale.
                if(argument.getAsTemplate().getAsDependentTemplateName()) {
                    auto name = rewrite_template_name(argument.getAsTemplate(), policy);
                    if(name && *name != argument.getAsTemplate()) {
                        out.emplace_back(*name);
                        changed = true;
                        continue;
                    }
                }
                out.push_back(argument);
                break;
            }

            case clang::TemplateArgument::TemplateExpansion: {
                /// `Fs...` splices its bound template pack, symmetric
                /// with the type and expression pack paths.
                if(auto TTP = llvm::dyn_cast_or_null<clang::TemplateTemplateParmDecl>(
                       argument.getAsTemplateOrTemplatePattern().getAsTemplateDecl())) {
                    auto* bound = bound_argument(TTP, TTP->getDepth(), TTP->getIndex());
                    if(bound && bound->getKind() == clang::TemplateArgument::Pack) {
                        out.append(bound->pack_begin(), bound->pack_end());
                        changed = true;
                        continue;
                    }
                }
                out.push_back(argument);
                break;
            }

            default: {
                out.push_back(argument);
                break;
            }
        }
    }

    return changed;
}

std::optional<PseudoInstantiator::PackBindings>
    PseudoInstantiator::pack_bindings(const clang::TemplateArgument& pattern) {
    auto packs = packs_in(pattern);
    /// Packs their own template leaves bound to themselves expand as
    /// written: rewritten whole, the pattern reads no binding of theirs.
    if(ranges::all_of(packs, [&](const PackParameter& pack) {
           return pack.decl && free({pack.decl, pack.depth, pack.index});
       })) {
        return std::nullopt;
    }

    PackBindings bindings;
    for(auto& pack: packs) {
        auto handle = stack.find_slot(pack.decl, pack.depth, pack.index);
        if(!handle) {
            return std::nullopt;
        }
        auto& bound = stack.slot(*handle);
        if(auto* target = pack.decl ? renaming_target(bound, pack.decl) : nullptr) {
            if(recording) {
                recording->renamed(
                    {
                        .parameter = {pack.decl, pack.depth, pack.index},
                        .target = target
                },
                    handle->first);
                recording->found_free({
                    {target, target->getDepth(), target->getIndex()}
                });
            }
        } else {
            read_frame(handle->first);
        }
        if(bound.getKind() != clang::TemplateArgument::Pack ||
           (!bindings.packs.empty() && bound.pack_size() != bindings.length)) {
            return std::nullopt;
        }
        bindings.length = bound.pack_size();
        if(!ranges::contains(bindings.packs, *handle, &PackBindings::Pack::slot)) {
            bindings.packs.push_back({*handle, bound});
        }
    }
    return bindings;
}

bool PseudoInstantiator::PackBindings::select(InstantiationStack& stack, unsigned index) const {
    /// An element that is itself an expansion (a pack bound to the
    /// caller's `Ts...`) stands for elements of a length not known: the
    /// pattern expands over its pattern in turn.
    bool expansion = false;
    for(auto& [handle, pack]: packs) {
        auto element = pack.pack_begin()[index];
        if(element.isPackExpansion()) {
            element = element.getPackExpansionPattern();
            expansion = true;
        }
        stack.slot(handle) = element;
    }
    return expansion;
}

void PseudoInstantiator::PackBindings::restore(InstantiationStack& stack) const {
    for(auto& [handle, pack]: packs) {
        stack.slot(handle) = pack;
    }
}

bool PseudoInstantiator::visit_expansion(clang::PackExpansionExpr* expansion,
                                         llvm::function_ref<bool(const clang::Expr*)> visit) {
    auto* pattern = expansion->getPattern();
    auto bindings = pack_bindings(clang::TemplateArgument(pattern, false));
    if(!bindings) {
        return false;
    }
    auto reset = llvm::make_scope_exit([&] { bindings->restore(stack); });
    for(unsigned i = 0; i < bindings->length; i += 1) {
        if(bindings->select(stack, i) || !visit(pattern)) {
            return false;
        }
    }
    return true;
}

std::optional<llvm::SmallVector<clang::TemplateArgument, 4>>
    PseudoInstantiator::expand_pack_pattern(clang::QualType pattern, Policy policy) {
    auto bindings = pack_bindings(clang::TemplateArgument(pattern));
    if(!bindings) {
        return std::nullopt;
    }
    auto restore = llvm::make_scope_exit([&] { bindings->restore(stack); });
    llvm::SmallVector<clang::TemplateArgument, 4> expanded;
    for(unsigned k = 0; k < bindings->length; k += 1) {
        bool expansion = bindings->select(stack, k);
        auto element = rewrite(pattern, policy);
        if(element == pattern || element->containsUnexpandedParameterPack() != expansion) {
            return std::nullopt;
        }
        expanded.emplace_back(expansion ? context.getPackExpansionType(element, std::nullopt)
                                        : element);
    }
    return expanded;
}

std::optional<clang::TemplateName>
    PseudoInstantiator::rewrite_template_name(clang::TemplateName name, Policy policy) {
    auto* dependent = name.getAsDependentTemplateName();
    auto NNS = rewrite_specifier(dependent->getQualifier(), policy);
    if(NNS == dependent->getQualifier()) {
        return name;
    }
    if(NNS.isDependent()) {
        return context.getDependentTemplateName(
            clang::DependentTemplateStorage(NNS,
                                            dependent->getName(),
                                            dependent->hasTemplateKeyword()));
    }
    auto* identifier = dependent->getName().getIdentifier();
    auto* decl =
        identifier ? llvm::dyn_cast_or_null<clang::TemplateDecl>(preferred(lookup(NNS, identifier)))
                   : nullptr;
    if(!decl) {
        return std::nullopt;
    }
    return clang::TemplateName(decl);
}

clang::NestedNameSpecifier PseudoInstantiator::rewrite_specifier(clang::NestedNameSpecifier NNS,
                                                                 Policy policy) {
    /// Only type components can contain substitutable parameters; a
    /// dependent chain (`base::type::inner`) is a DependentNameType whose
    /// own qualifier the rewrite recurses into.
    if(!NNS || NNS.getKind() != clang::NestedNameSpecifier::Kind::Type) {
        return NNS;
    }

    auto type = rewrite(clang::QualType(NNS.getAsType(), 0), policy);
    if(type.getTypePtr() == NNS.getAsType()) {
        return NNS;
    }
    return clang::NestedNameSpecifier(type.getTypePtr());
}

}  // namespace clice::types
