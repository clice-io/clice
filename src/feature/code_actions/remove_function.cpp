module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :semantic.display;
import :semantic.identity;
import :semantic.semantics;
import :support.text;

namespace clice::feature::action {

namespace {

/// Whether removing every declaration of the function leaves the program
/// meaning what it did wherever nothing names it: no constructor,
/// destructor, conversion or operator, which run without their name; no
/// virtual function, which a call through its class runs; no deleted
/// function or specialization, which change what other calls choose; no
/// entry point, or function its attributes keep alive.
bool removable(const clang::FunctionDecl* function) {
    if(llvm::isa<clang::CXXConstructorDecl,
                 clang::CXXDestructorDecl,
                 clang::CXXConversionDecl,
                 clang::CXXDeductionGuideDecl>(function) ||
       function->isOverloadedOperator() || function->isDeleted() || function->isDefaulted() ||
       function->isImplicit() ||
       function->getTemplateSpecializationKind() == clang::TSK_ExplicitSpecialization ||
       function->isMSVCRTEntryPoint() || function->hasAttr<clang::UsedAttr>() ||
       function->hasAttr<clang::RetainAttr>() || function->hasAttr<clang::DLLExportAttr>() ||
       function->hasAttr<clang::ConstructorAttr>() || function->hasAttr<clang::DestructorAttr>() ||
       function->hasAttr<clang::WeakAttr>()) {
        return false;
    }
    if(const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(function);
       method && method->isVirtual()) {
        return false;
    }
    // A freestanding program's entry point too, which the language leaves
    // unnamed.
    if(function->getName() == "main" &&
       function->getDeclContext()->getRedeclContext()->isTranslationUnit()) {
        return false;
    }
    if(const auto* pattern = function->getDescribedFunctionTemplate()) {
        for(const auto* specialization: pattern->specializations()) {
            if(specialization->getTemplateSpecializationKind() ==
               clang::TSK_ExplicitSpecialization) {
                return false;
            }
        }
    }
    return ranges::none_of(function->redecls(), [](const clang::FunctionDecl* redecl) {
        return redecl->getFriendObjectKind() != clang::Decl::FOK_None;
    });
}

/// The function a reference names, an instantiation standing for the
/// template's own declaration.
const clang::FunctionDecl* written_function(const clang::FunctionDecl* function) {
    if(const auto* pattern = function->getTemplateInstantiationPattern(false)) {
        return pattern;
    }
    return function;
}

/// Whether an alias attribute in the focus file names the function by its
/// symbol, which no reference records (`__attribute__((alias("f")))`).
bool aliased(CompilationUnit& unit, const clang::FunctionDecl* function) {
    bool found = false;
    for_each_file_scope_decl(unit, [&](const clang::Decl* decl) {
        const auto* alias = decl->getAttr<clang::AliasAttr>();
        found |= alias && alias->getAliasee() == function->getName();
    });
    return found;
}

/// Whether the compile used the function: itself, an alias attribute
/// naming it among the uses, or an instantiation of it, a template's or a
/// class template's member's.
bool referenced(const clang::FunctionDecl* function) {
    if(function->isReferenced() || function->isUsed()) {
        return true;
    }
    if(const auto* pattern = function->getDescribedFunctionTemplate()) {
        return ranges::any_of(pattern->specializations(),
                              [](const clang::FunctionDecl* each) { return each->isReferenced(); });
    }
    const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(function->getDeclContext());
    const auto* described = record ? record->getDescribedClassTemplate() : nullptr;
    if(!described) {
        return false;
    }
    const auto* canonical = function->getCanonicalDecl();
    return ranges::any_of(described->specializations(), [&](const auto* specialization) {
        return ranges::any_of(specialization->lookup(function->getDeclName()),
                              [&](const clang::NamedDecl* found) {
                                  const auto* member = found->getAsFunction();
                                  return member && member->isReferenced() &&
                                         written_function(member)->getCanonicalDecl() == canonical;
                              });
    });
}

/// Where the definitions the compile instantiated name the function: an
/// argument-dependent call is resolved only there.
struct InstantiatedUses : clang::RecursiveASTVisitor<InstantiatedUses> {
    explicit InstantiatedUses(const clang::FunctionDecl* canonical) : canonical(canonical) {}

    bool VisitDeclRefExpr(clang::DeclRefExpr* expr) {
        add(expr->getDecl(), expr->getLocation());
        return true;
    }

    bool VisitMemberExpr(clang::MemberExpr* expr) {
        add(expr->getMemberDecl(), expr->getMemberLoc());
        return true;
    }

    void add(const clang::ValueDecl* decl, clang::SourceLocation location) {
        const auto* function = llvm::dyn_cast<clang::FunctionDecl>(decl);
        if(function && written_function(function)->getCanonicalDecl() == canonical) {
            locations.push_back(location);
        }
    }

    const clang::FunctionDecl* canonical;
    std::vector<clang::SourceLocation> locations;
};

}  // namespace

void remove_function(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto focus = unit.focus_file();
    auto content = focus.content();
    const auto* function = ctx.node.get<clang::FunctionDecl>();
    if(function->isInvalidDecl() || !function->getIdentifier() || !removable(function)) {
        return;
    }
    const auto* canonical = function->getCanonicalDecl();
    auto subject = std::format("'{}'", display::name_of(function, {.qualified = false}));

    // The text of each declaration in this file, which goes; one a macro
    // writes or a conditional directive splits keeps the function.
    std::vector<LocalSourceRange> removed;
    for(const auto* redecl: function->redecls()) {
        if(!focus.offset(redecl->getLocation())) {
            continue;
        }
        if(shares_statement(written_declaration(redecl))) {
            return;
        }
        auto extent = declaration_extent(unit, written_declaration(redecl));
        auto name = editable_range(unit, redecl->getLocation());
        auto range = extent && name && extent->file == focus.file()
                         ? declaration_removal(content,
                                               focus.lexical(),
                                               unit.comments(focus.file()),
                                               extent->range,
                                               name->begin)
                         : std::nullopt;
        if(!range) {
            return;
        }
        removed.push_back(*range);
    }
    if(removed.empty()) {
        return;
    }
    ranges::sort(removed, {}, &LocalSourceRange::begin);

    // What this file names of the function, but in the function's own
    // bodies, and what the instantiated definitions name of it, in this file
    // or elsewhere.
    llvm::SmallVector<std::uint32_t, 4> used;
    bool names_itself = false;
    bool used_elsewhere = false;
    auto add_use = [&](clang::SourceLocation location) {
        auto offset = focus.offset(location);
        if(!offset) {
            used_elsewhere = true;
        } else if(ranges::any_of(removed,
                                 [&](LocalSourceRange range) { return range.contains(*offset); })) {
            names_itself = true;
        } else {
            used.push_back(*offset);
        }
    };
    for(const auto& entry: unit.get<Semantics>().node_entries()) {
        if(!entry.node.is_ast()) {
            break;
        }
        if(entry.flags.in_instantiation) {
            continue;
        }
        for(auto& reference: resolve_references(entry.node)) {
            const auto* target = reference.decl->getAsFunction();
            if(target && written_function(target)->getCanonicalDecl() == canonical &&
               !reference.kind.declares() && reference.location.isValid()) {
                add_use(reference.location);
            }
        }
    }
    InstantiatedUses instantiated(canonical);
    for(const auto* decl: unit.instantiations()) {
        instantiated.TraverseDecl(const_cast<clang::Decl*>(decl));
    }
    ranges::for_each(instantiated.locations, add_use);

    CodeAction action{
        .title = std::format("Remove {}", subject),
        .kind = action_kind::remove_function,
        .index = UsesRequest{.symbols = {unit.get<EntityTable>().entity(function)},
                             .subject = subject,
                             .remove = true},
    };
    if(!used.empty()) {
        action.disabled = std::format("{} is used on {}", subject, focus_lines(unit, used));
    } else if(used_elsewhere) {
        action.disabled = std::format("{} is used outside this file", subject);
    } else if((!names_itself && referenced(function)) || aliased(unit, function)) {
        // The compile saw a use no name written here makes: in another file,
        // or an alias attribute naming it.
        action.disabled = std::format("{} is still used in this compile", subject);
    } else {
        for(auto range: removed) {
            action.edits.push_back({range, ""});
        }
    }
    out.push_back(std::move(action));
}

}  // namespace clice::feature::action
