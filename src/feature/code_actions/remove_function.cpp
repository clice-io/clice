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
       function->isOverloadedOperator() || function->isDeleted() ||
       function->isDefaulted() || function->isImplicit() ||
       function->getTemplateSpecializationKind() == clang::TSK_ExplicitSpecialization ||
       function->hasAttr<clang::UsedAttr>() || function->hasAttr<clang::ConstructorAttr>() ||
       function->hasAttr<clang::DestructorAttr>() || function->hasAttr<clang::WeakAttr>()) {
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
        if(!redecl->getLocation().isFileID() ||
           !focus.contains(unit.file_id(redecl->getLocation()))) {
            continue;
        }
        auto extent = declaration_extent(unit, written_declaration(redecl));
        auto range = extent && extent->file == focus.file()
                         ? declaration_removal(content,
                                               focus.lexical(),
                                               unit.comments(focus.file()),
                                               extent->range)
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
    // bodies.
    llvm::SmallVector<std::uint32_t, 4> used;
    bool names_itself = false;
    auto entries = unit.get<Semantics>().node_entries();
    for(const auto& entry: entries) {
        if(!entry.node.is_ast()) {
            break;
        }
        if(entry.flags.in_instantiation) {
            continue;
        }
        for(auto& reference: resolve_references(entry.node)) {
            const auto* target = reference.decl->getAsFunction();
            if(!target || target->getCanonicalDecl() != canonical || reference.kind.declares() ||
               reference.location.isInvalid()) {
                continue;
            }
            auto offset = focus.offset(reference.location);
            if(offset && ranges::any_of(removed, [&](LocalSourceRange range) {
                   return range.contains(*offset);
               })) {
                names_itself = true;
                continue;
            }
            if(offset) {
                used.push_back(*offset);
            }
        }
    }

    CodeAction action{
        .title = std::format("Remove {}", subject),
        .kind = action_kind::remove_function,
        .index = UsesRequest{.symbols = {unit.get<EntityTable>().entity(function)},
                             .subject = subject,
                             .remove = true},
    };
    if(!used.empty()) {
        action.disabled = std::format("{} is used on {}", subject, focus_lines(unit, used));
    } else if(!names_itself && function->isReferenced()) {
        // The compile saw a use the file does not write: in another file, or
        // in an instantiation of a template the function's name reaches.
        action.disabled = std::format("{} is used outside this file", subject);
    } else {
        for(auto range: removed) {
            action.edits.push_back({range, ""});
        }
    }
    out.push_back(std::move(action));
}

}  // namespace clice::feature::action
