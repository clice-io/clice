module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :semantic.identity;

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
    /// An enumerator's name, the scope it is written in, and its qualifier:
    /// none, a name of the enum (`Color::Red`, through an alias `Tone::Red`)
    /// or another (`Holder::Red`).
    struct Named {
        enum class Qualifier : std::uint8_t { None, Enum, Other };

        clang::SourceLocation location;
        const clang::DeclContext* scope;
        Qualifier qualifier;
    };

    Uses(CompilationUnit& unit, const clang::EnumDecl* enumeration) :
        unit(unit), context(unit.context()), enumeration(enumeration),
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
        bool labels_name_it = true;
        for(auto* label = statement->getSwitchCaseList(); label;
            label = label->getNextSwitchCase()) {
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

    bool TraverseDecl(clang::Decl* decl) {
        auto* scope = llvm::dyn_cast_if_present<clang::DeclContext>(decl);
        if(scope) {
            scopes.push_back(scope);
        }
        bool result = RecursiveASTVisitor::TraverseDecl(decl);
        if(scope) {
            scopes.pop_back();
        }
        return result;
    }

    /// Where a constant expression takes the value as a number without a
    /// conversion written in the AST: a bit-field's width, an array's bound.
    bool VisitFieldDecl(clang::FieldDecl* field) {
        if(field->isBitField() && of_type(field->getBitWidth()->IgnoreImpCasts())) {
            converted.push_back(field->getBitWidth()->getExprLoc());
        }
        return true;
    }

    bool VisitArrayTypeLoc(clang::ArrayTypeLoc array) {
        if(const auto* size = array.getSizeExpr(); size && of_type(size->IgnoreImpCasts())) {
            converted.push_back(size->getExprLoc());
        }
        return true;
    }

    bool VisitImplicitCastExpr(clang::ImplicitCastExpr* cast) {
        if(of_type(cast->getSubExpr()) && !of_type(cast) && !exempt.contains(cast)) {
            converted.push_back(cast->getExprLoc());
        }
        return true;
    }

    /// A function template another file defines gets the value as the
    /// enum's own type and converts it where the editor's compile reads no
    /// body (`increment(Red)`, `values.emplace_back(Red)`).
    bool VisitCallExpr(clang::CallExpr* call) {
        add_template_arguments(call->getDirectCallee(), {call->getArgs(), call->getNumArgs()});
        return true;
    }

    bool VisitCXXConstructExpr(clang::CXXConstructExpr* construct) {
        add_template_arguments(construct->getConstructor(),
                               {construct->getArgs(), construct->getNumArgs()});
        return true;
    }

    void add_template_arguments(const clang::FunctionDecl* callee,
                                llvm::ArrayRef<const clang::Expr*> arguments) {
        const auto* primary = callee ? callee->getPrimaryTemplate() : nullptr;
        if(!primary || unit.focus_file().offset(primary->getLocation())) {
            return;
        }
        for(const auto* argument: arguments) {
            if(of_type(argument->IgnoreParens())) {
                passed.push_back(argument->getExprLoc());
            }
        }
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
            using enum Named::Qualifier;
            auto qualifier = expr->getQualifier();
            auto kind =
                !qualifier ? None
                : qualifier.getKind() == clang::NestedNameSpecifier::Kind::Type &&
                        context.hasSameUnqualifiedType(clang::QualType(qualifier.getAsType(), 0),
                                                       type)
                    ? Enum
                    : Other;
            named.push_back({
                expr->getLocation(),
                scopes.back(),
                kind,
            });
        }
        return true;
    }

    /// A scoped enum's enumerator is no member of the class around it,
    /// which `object.name` asks for.
    bool VisitMemberExpr(clang::MemberExpr* expr) {
        if(const auto* enumerator = llvm::dyn_cast<clang::EnumConstantDecl>(expr->getMemberDecl());
           enumerator && enumerator->getDeclContext() == enumeration) {
            outside_scope.push_back(expr->getMemberLoc());
        }
        return true;
    }

    /// A using-declaration of an enumerator names it as a member of the
    /// scope around the enum, which a scoped one is not.
    bool VisitUsingDecl(clang::UsingDecl* declaration) {
        for(const auto* shadow: declaration->shadows()) {
            if(shadow->getTargetDecl()->getDeclContext() == enumeration) {
                outside_scope.push_back(declaration->getLocation());
            }
        }
        return true;
    }

    CompilationUnit& unit;
    clang::ASTContext& context;
    const clang::EnumDecl* enumeration;
    clang::QualType type;
    llvm::DenseSet<const clang::Expr*> exempt;
    std::vector<const clang::DeclContext*> scopes;
    std::vector<clang::SourceLocation> converted;
    std::vector<clang::SourceLocation> outside_scope;
    std::vector<clang::SourceLocation> passed;
    std::vector<Named> named;
};

/// The lines of the focus file holding `locations`, or that they lie
/// outside it.
std::string where(CompilationUnit& unit, llvm::ArrayRef<clang::SourceLocation> locations) {
    llvm::SmallVector<std::uint32_t, 4> offsets;
    for(auto location: locations) {
        if(auto offset = unit.focus_file().offset(location)) {
            offsets.push_back(*offset);
        }
    }
    return offsets.empty() ? "outside this file" : "on " + focus_lines(unit, offsets);
}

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

    Uses uses(unit, enumeration);
    for_each_file_scope_decl(unit, [&](const clang::Decl* decl) {
        uses.scopes.push_back(decl->getDeclContext());
        uses.TraverseDecl(const_cast<clang::Decl*>(decl));
        uses.scopes.pop_back();
    });

    std::vector<Edit> edits;
    // A scoped enum's underlying type is `int` unless it says another; an
    // unscoped one not saying it takes what holds its values, which `int`
    // may not.
    auto int_width = context.getIntWidth(context.IntTy);
    if(!enumeration->isFixed() && (enumeration->getNumPositiveBits() >= int_width ||
                                   enumeration->getNumNegativeBits() > int_width)) {
        auto name_range = editable_file_range(unit, enumeration->getLocation());
        if(!name_range) {
            return;
        }
        edits.push_back({
            name_range->file,
            {{name_range->range.end, name_range->range.end},
                    std::format(" : {}", enumeration->getIntegerType().getAsString())}
        });
    }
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
    // scope already. Where nothing qualifies it, the enum's name must find
    // the enum.
    auto own = editable_file_range(unit, enumeration->getSourceRange());
    llvm::DenseSet<std::uint32_t> qualified;
    for(const auto& use: uses.named) {
        auto range = editable_range(unit, use.location);
        if(!range) {
            return;
        }
        using enum Uses::Named::Qualifier;
        if(use.qualifier == Enum ||
           (own && own->file == focus.file() && own->range.contains(range->begin))) {
            continue;
        }
        if(use.qualifier == None) {
            auto found =
                unqualified_lookup(use.scope, enumeration->getDeclName(), {.before_scope = true});
            if(found != decltype(found){entity_of(enumeration)}) {
                return;
            }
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
        action.disabled =
            std::format("{} converts to another type {}", subject, where(unit, uses.converted));
    } else if(!uses.passed.empty()) {
        action.disabled =
            std::format("{} is passed to a template another file defines {}, which may convert it",
                        subject,
                        where(unit, uses.passed));
    } else if(!uses.outside_scope.empty()) {
        action.disabled = std::format("an enumerator of {} is named as a member of its scope {}",
                                      subject,
                                      where(unit, uses.outside_scope));
    } else {
        add_edits(unit, action, std::move(edits));
    }
    out.push_back(std::move(action));
}

}  // namespace clice::feature::action
