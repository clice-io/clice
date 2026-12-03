module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :semantic.identity;

namespace clice::feature::action {

namespace {

/// What the focus file does with an unscoped enumeration that a scoped one
/// would not allow: the conversions of its values to another type it relies
/// on — a promotion in arithmetic, a comparison with a number, a condition,
/// an argument, an array bound, a template argument —, and the names of its
/// enumerators it writes, which a scoped one keeps in its own scope. A
/// comparison of two of its values, and a switch over it whose labels all
/// name it, need no conversion once it is scoped.
struct Uses : clang::RecursiveASTVisitor<Uses> {
    Uses(clang::ASTContext& context, const clang::EnumDecl* enumeration) :
        context(context), enumeration(enumeration),
        type(context.getCanonicalType(context.getCanonicalTagType(enumeration))) {}

    bool shouldVisitTemplateInstantiations() const {
        return true;
    }

    bool of_type(const clang::Expr* expr) const {
        return !expr->getType().isNull() && context.hasSameUnqualifiedType(expr->getType(), type);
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
        std::vector<const clang::Expr*> labels;
        for(auto* label = statement->getSwitchCaseList(); label;
            label = label->getNextSwitchCase()) {
            if(auto* named = llvm::dyn_cast<clang::CaseStmt>(label)) {
                labels.push_back(named->getLHS());
                if(named->getRHS()) {
                    labels.push_back(named->getRHS());
                }
            }
        }
        if(ranges::all_of(labels, [&](const clang::Expr* label) {
               return of_type(label->IgnoreImpCasts());
           })) {
            exempt_conversions(condition);
            ranges::for_each(labels, [&](const clang::Expr* label) { exempt_conversions(label); });
        }
        return true;
    }

    bool VisitImplicitCastExpr(clang::ImplicitCastExpr* cast) {
        if(of_type(cast->getSubExpr()) && !of_type(cast) && !exempt.contains(cast)) {
            converted.push_back(cast->getExprLoc());
        }
        return true;
    }

    /// An array's bound and a template argument take the value as a number
    /// without a conversion the AST writes (`names[Count]`).
    bool VisitArrayTypeLoc(clang::ArrayTypeLoc array) {
        if(const auto* size = array.getSizeExpr(); size && of_type(size->IgnoreImpCasts())) {
            converted.push_back(size->getExprLoc());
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

    /// An enumerator's name, but one the enum's name qualifies already
    /// (`Color::Red`).
    bool VisitDeclRefExpr(clang::DeclRefExpr* expr) {
        auto qualifier = expr->getQualifier();
        if(expr->getDecl()->getDeclContext() == enumeration &&
           !(qualifier.getKind() == clang::NestedNameSpecifier::Kind::Type &&
             context.hasSameUnqualifiedType(clang::QualType(qualifier.getAsType(), 0), type))) {
            named.push_back(expr->getLocation());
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
    // An enumerator's name the scoped enum's own scope takes, but in the
    // enumerators' own initializers, in that scope already.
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
            offsets.push_back(*focus.offset(location));
        }
        action.disabled =
            std::format("{} converts to another type on {}", subject, focus_lines(unit, offsets));
    } else {
        add_edits(unit, action, std::move(edits));
    }
    out.push_back(std::move(action));
}

}  // namespace clice::feature::action
