module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :semantic.identity;
import :support.text;
import :syntax.lexical_scan;

namespace clice::feature::action {

namespace {

/// What the focus file does with an unscoped enumeration that a scoped one
/// would not allow: the conversions of its values to another type it relies
/// on — a promotion in arithmetic, a comparison with a number, a condition,
/// an argument of a numeric parameter, a template argument —, and the names
/// of its enumerators it writes unqualified, which a scoped one keeps in its
/// own scope. A comparison of two of its values, and a switch over it whose
/// labels all name it, need no conversion once it is scoped.
struct Uses : clang::RecursiveASTVisitor<Uses> {
    Uses(clang::ASTContext& context, const clang::EnumDecl* enumeration) :
        context(context), enumeration(enumeration),
        type(context.getCanonicalType(context.getCanonicalTagType(enumeration))) {}

    bool shouldVisitTemplateInstantiations() const {
        return true;
    }

    bool of_type(const clang::Expr* expr) const {
        return !expr->getType().isNull() &&
               context.hasSameUnqualifiedType(expr->getType(), type);
    }

    /// The conversions on the way from the value to where `expr` uses it.
    void exempt_conversions(const clang::Expr* expr) {
        while(true) {
            if(const auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(expr)) {
                exempt.insert(cast);
                expr = cast->getSubExpr();
            } else if(const auto* full = llvm::dyn_cast<clang::FullExpr>(expr)) {
                expr = full->getSubExpr();
            } else if(const auto* parens = llvm::dyn_cast<clang::ParenExpr>(expr)) {
                expr = parens->getSubExpr();
            } else {
                return;
            }
        }
    }

    bool VisitBinaryOperator(clang::BinaryOperator* op) {
        if(op->isComparisonOp() && of_type(op->getLHS()->IgnoreImpCasts()) &&
           of_type(op->getRHS()->IgnoreImpCasts())) {
            exempt_conversions(op->getLHS());
            exempt_conversions(op->getRHS());
        }
        return true;
    }

    bool VisitSwitchStmt(clang::SwitchStmt* statement) {
        const auto* condition = statement->getCond();
        if(!condition || !of_type(condition->IgnoreImpCasts())) {
            return true;
        }
        bool labels_name_it = true;
        for(auto* label = statement->getSwitchCaseList(); label; label = label->getNextSwitchCase()) {
            if(auto* named = llvm::dyn_cast<clang::CaseStmt>(label)) {
                labels_name_it &= of_type(named->getLHS()->IgnoreImpCasts()) &&
                                  (!named->getRHS() || of_type(named->getRHS()->IgnoreImpCasts()));
            }
        }
        if(labels_name_it) {
            exempt_conversions(condition);
            for(auto* label = statement->getSwitchCaseList(); label;
                label = label->getNextSwitchCase()) {
                if(auto* named = llvm::dyn_cast<clang::CaseStmt>(label)) {
                    exempt_conversions(named->getLHS());
                    if(named->getRHS()) {
                        exempt_conversions(named->getRHS());
                    }
                }
            }
        }
        return true;
    }

    bool VisitImplicitCastExpr(clang::ImplicitCastExpr* cast) {
        if(of_type(cast->getSubExpr()) && !of_type(cast) && !exempt.contains(cast)) {
            converted.push_back(cast->getExprLoc());
        }
        return true;
    }

    bool TraverseTemplateArgumentLoc(const clang::TemplateArgumentLoc& argument) {
        if(argument.getArgument().getKind() == clang::TemplateArgument::Expression &&
           of_type(argument.getArgument().getAsExpr()->IgnoreImpCasts())) {
            converted.push_back(argument.getLocation());
        }
        return RecursiveASTVisitor::TraverseTemplateArgumentLoc(argument);
    }

    bool VisitDeclRefExpr(clang::DeclRefExpr* expr) {
        if(const auto* enumerator = llvm::dyn_cast<clang::EnumConstantDecl>(expr->getDecl());
           enumerator && enumerator->getDeclContext() == enumeration) {
            named.push_back(expr->getLocation());
        }
        return true;
    }

    bool VisitUsingDecl(clang::UsingDecl* declaration) {
        for(const auto* shadow: declaration->shadows()) {
            if(shadow->getTargetDecl()->getDeclContext() == enumeration) {
                converted.push_back(declaration->getLocation());
            }
        }
        return true;
    }

    clang::ASTContext& context;
    const clang::EnumDecl* enumeration;
    clang::QualType type;
    llvm::DenseSet<const clang::Expr*> exempt;
    std::vector<clang::SourceLocation> converted;
    std::vector<clang::SourceLocation> named;
};

}  // namespace

void scopify_enum(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto& context = unit.context();
    auto focus = unit.focus_file();
    auto content = focus.content();
    const auto* enumeration = ctx.node.get<clang::EnumDecl>();
    if(!unit.lang_options().CPlusPlus11 || enumeration->isScoped() ||
       !enumeration->isThisDeclarationADefinition() || !enumeration->getIdentifier() ||
       enumeration->isInvalidDecl() || enumeration->isDependentContext()) {
        return;
    }
    auto name = enumeration->getName();
    auto subject = std::format("'{}'", name);

    Uses uses(context, enumeration);
    for_each_file_scope_decl(unit, [&](const clang::Decl* decl) {
        uses.TraverseDecl(const_cast<clang::Decl*>(decl));
    });

    std::vector<Edit> edits;
    // `enum` becomes `enum class` in each declaration.
    for(const auto* redecl: enumeration->redecls()) {
        auto keyword = editable_file_range(unit, redecl->getBeginLoc());
        if(!keyword) {
            return;
        }
        edits.push_back({
            keyword->file,
            {{keyword->range.end, keyword->range.end}, " class"}
        });
    }
    // An enumerator's name the scoped enum's own scope takes, but where the
    // name already says it, or the enumerators' own initializers, in that
    // scope already.
    const auto& lexical = focus.lexical();
    auto own = editable_file_range(unit, enumeration->getSourceRange());
    llvm::DenseSet<std::uint32_t> qualified;
    for(auto location: uses.named) {
        auto range = editable_range(unit, location);
        if(!range) {
            return;
        }
        if(own && own->file == focus.file() && own->range.contains(range->begin)) {
            continue;
        }
        auto index = lexical.token_at(range->begin);
        auto colons = code_before(lexical.tokens, index);
        auto scope = colons ? code_before(lexical.tokens, *colons) : std::nullopt;
        if(scope && focus.kind(lexical.tokens[*colons]) == clang::tok::coloncolon &&
           lexical.tokens[*scope].text(content) == name) {
            continue;
        }
        if(qualified.insert(range->begin).second) {
            edits.push_back({
                focus.file(),
                {{range->begin, range->begin}, std::format("{}::", name)}
            });
        }
    }

    CodeAction action{
        .title = std::format("Convert {} to a scoped enum", subject),
        .kind = action_kind::scopify_enum,
    };
    auto& entities = unit.get<EntityTable>();
    UsesRequest request{.symbols = {entities.entity(enumeration)}, .subject = subject};
    for(const auto* enumerator: enumeration->enumerators()) {
        request.symbols.push_back(entities.entity(enumerator));
    }
    action.index = std::move(request);
    if(!uses.converted.empty()) {
        llvm::SmallVector<std::uint32_t, 4> offsets;
        for(auto location: uses.converted) {
            if(auto offset = focus.offset(location)) {
                offsets.push_back(*offset);
            }
        }
        action.disabled =
            std::format("{} converts to another type on {}", subject, focus_lines(unit, offsets));
    } else {
        add_edits(unit, action, std::move(edits));
    }
    out.push_back(std::move(action));
}

}  // namespace clice::feature::action
