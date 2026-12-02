module clice;

import :compile.compilation;
import :feature.code_actions.action;

namespace clice::feature::action {

namespace {

/// The operator `rhs op lhs` writes `lhs op rhs` with: the mirrored
/// relation, a commutative operator itself; none for an operator whose
/// operands do not commute (`-`, `<=>`), sequence (`,`) or assign.
std::optional<clang::BinaryOperatorKind> mirrored(clang::BinaryOperatorKind op) {
    switch(op) {
        case clang::BO_LT: return clang::BO_GT;
        case clang::BO_GT: return clang::BO_LT;
        case clang::BO_LE: return clang::BO_GE;
        case clang::BO_GE: return clang::BO_LE;
        case clang::BO_Mul:
        case clang::BO_Add:
        case clang::BO_EQ:
        case clang::BO_NE:
        case clang::BO_And:
        case clang::BO_Xor:
        case clang::BO_Or:
        case clang::BO_LAnd:
        case clang::BO_LOr: return op;
        default: return std::nullopt;
    }
}

/// The operator's precedence level, the tightest binding first.
int precedence(clang::BinaryOperatorKind op) {
    switch(op) {
        case clang::BO_PtrMemD:
        case clang::BO_PtrMemI: return 0;
        case clang::BO_Mul:
        case clang::BO_Div:
        case clang::BO_Rem: return 1;
        case clang::BO_Add:
        case clang::BO_Sub: return 2;
        case clang::BO_Shl:
        case clang::BO_Shr: return 3;
        case clang::BO_Cmp: return 4;
        case clang::BO_LT:
        case clang::BO_GT:
        case clang::BO_LE:
        case clang::BO_GE: return 5;
        case clang::BO_EQ:
        case clang::BO_NE: return 6;
        case clang::BO_And: return 7;
        case clang::BO_Xor: return 8;
        case clang::BO_Or: return 9;
        case clang::BO_LAnd: return 10;
        case clang::BO_LOr: return 11;
        default: return 12;
    }
}

/// What evaluating an operand does that the order of evaluation can show:
/// a write (an assignment, an increment), a volatile read, a call of a
/// function that is neither a const member function nor declared pure, an
/// allocation or a throw. And whether it can fail where the other operand
/// guards it (`p && p->x`, `x < max && x + 1 > y`): a dereference, a
/// subscript, arithmetic, which may overflow or divide by zero, a
/// conversion that may not fit, a call, a read of a local declared without
/// an initializer, which the guard may be all that sets (`ready && x`), or
/// through a reference, or anything not known to be a plain read.
struct Effects : clang::RecursiveASTVisitor<Effects> {
    explicit Effects(clang::ASTContext& context) : context(context) {}

    bool VisitStmt(clang::Stmt* stmt) {
        if(!llvm::isa<clang::DeclRefExpr,
                      clang::IntegerLiteral,
                      clang::FloatingLiteral,
                      clang::CharacterLiteral,
                      clang::CXXBoolLiteralExpr,
                      clang::CXXNullPtrLiteralExpr,
                      clang::StringLiteral,
                      clang::ParenExpr,
                      clang::ImplicitCastExpr,
                      clang::UnaryOperator,
                      clang::BinaryOperator,
                      clang::ConditionalOperator,
                      clang::MemberExpr>(stmt)) {
            may_fail = true;
        }
        return true;
    }

    bool VisitUnaryOperator(clang::UnaryOperator* op) {
        writes |= op->isIncrementDecrementOp();
        may_fail |= op->getOpcode() == clang::UO_Deref || op->getOpcode() == clang::UO_Minus;
        return true;
    }

    /// Ordering pointers is defined only within one object (`p && p < end`).
    bool VisitBinaryOperator(clang::BinaryOperator* op) {
        writes |= op->isAssignmentOp();
        may_fail |= op->isMultiplicativeOp() || op->isAdditiveOp() || op->isShiftOp() ||
                    op->isPtrMemOp() ||
                    (op->isRelationalOp() && op->getLHS()->getType()->isPointerType());
        return true;
    }

    /// A member may be one a flag beside it says is set (`r.valid &&
    /// r.value`).
    bool VisitMemberExpr(clang::MemberExpr*) {
        return may_fail = true;
    }

    bool VisitDeclRefExpr(clang::DeclRefExpr* expr) {
        const auto* variable = llvm::dyn_cast<clang::VarDecl>(expr->getDecl());
        may_fail |=
            variable && (variable->getType()->isReferenceType() ||
                         (variable->hasLocalStorage() && !llvm::isa<clang::ParmVarDecl>(variable) &&
                          !variable->hasInit()));
        return true;
    }

    bool VisitImplicitCastExpr(clang::ImplicitCastExpr* cast) {
        writes |= cast->getCastKind() == clang::CK_LValueToRValue &&
                  cast->getSubExpr()->getType().isVolatileQualified();
        switch(cast->getCastKind()) {
            case clang::CK_LValueToRValue:
            case clang::CK_NoOp:
            case clang::CK_IntegralCast:
            case clang::CK_IntegralToBoolean:
            case clang::CK_PointerToBoolean:
            case clang::CK_FloatingToBoolean:
            case clang::CK_IntegralToFloating:
            case clang::CK_ArrayToPointerDecay:
            case clang::CK_FunctionToPointerDecay:
            case clang::CK_NullToPointer: break;
            default: may_fail = true;
        }
        return true;
    }

    bool VisitCallExpr(clang::CallExpr* call) {
        const auto* callee = call->getDirectCallee();
        const auto* method = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(callee);
        writes |= !(method && method->isConst()) &&
                  !(callee &&
                    (callee->hasAttr<clang::PureAttr>() || callee->hasAttr<clang::ConstAttr>()));
        return true;
    }

    bool VisitCXXConstructExpr(clang::CXXConstructExpr* construct) {
        writes |= !construct->getConstructor()->isTrivial();
        return true;
    }

    bool VisitCXXNewExpr(clang::CXXNewExpr*) {
        return writes = true;
    }

    bool VisitCXXDeleteExpr(clang::CXXDeleteExpr*) {
        return writes = true;
    }

    bool VisitCXXThrowExpr(clang::CXXThrowExpr*) {
        return writes = true;
    }

    /// A constant reads nothing another operand may write.
    bool constant(const clang::Expr* expr) const {
        return !writes && expr->isEvaluatable(context);
    }

    clang::ASTContext& context;
    bool writes = false;
    bool may_fail = false;
};

Effects effects_of(clang::ASTContext& context, const clang::Expr* expr) {
    Effects effects(context);
    effects.TraverseStmt(const_cast<clang::Expr*>(expr));
    return effects;
}

/// The binary operator an expression writes, built in or overloaded.
std::optional<clang::BinaryOperatorKind> written_operator(const clang::Expr* expr) {
    expr = expr->IgnoreImplicit();
    if(const auto* op = llvm::dyn_cast<clang::BinaryOperator>(expr)) {
        return op->getOpcode();
    }
    if(const auto* rewritten = llvm::dyn_cast<clang::CXXRewrittenBinaryOperator>(expr)) {
        return rewritten->getOpcode();
    }
    if(const auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(expr);
       call && call->isInfixBinaryOp()) {
        return clang::BinaryOperator::getOverloadedOpcode(call->getOperator());
    }
    return std::nullopt;
}

/// Whether two characters side by side lex as one token (`+` and `+`, `-`
/// and `>`).
bool pastes(char before, char after) {
    constexpr std::string_view tokens[] = {
        "++", "--", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "&&", "||", "<<", ">>",
        "<=", ">=", "==", "!=", "->", "::", ".*", "<:", "<%", "%>", "%:", ":>", "##"};
    const char pair[] = {before, after};
    return ranges::contains(tokens, std::string_view(pair, 2));
}

/// Whether the operator's text sits directly in a template argument list,
/// where a `>` it turns into would close the list.
bool in_template_arguments(const SelectionTree::Node& node) {
    for(const auto* parent = node.parent; parent; parent = parent->parent) {
        if(parent->get<clang::TemplateArgumentLoc>()) {
            return true;
        }
        const auto* expr = parent->get<clang::Expr>();
        if(!llvm::isa_and_present<clang::BinaryOperator,
                                  clang::CXXOperatorCallExpr,
                                  clang::CXXRewrittenBinaryOperator,
                                  clang::UnaryOperator,
                                  clang::ConditionalOperator,
                                  clang::ImplicitCastExpr,
                                  clang::FullExpr>(expr)) {
            return false;
        }
    }
    return false;
}

}  // namespace

void swap_operands(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto& context = unit.context();
    // The innermost operator that swaps, up to the statement around it.
    const SelectionTree::Node* node = &ctx.node;
    const clang::BinaryOperator* op = nullptr;
    std::optional<clang::BinaryOperatorKind> swapped;
    for(; node && node->get<clang::Expr>(); node = node->parent) {
        op = node->get<clang::BinaryOperator>();
        swapped = op ? mirrored(op->getOpcode()) : std::nullopt;
        if(swapped) {
            break;
        }
    }
    if(!swapped || op->isTypeDependent() || op->getLHS()->isTypeDependent() ||
       op->getRHS()->isTypeDependent() || op->containsErrors()) {
        return;
    }

    const auto* lhs = op->getLHS();
    const auto* rhs = op->getRHS();
    // An operand of a class or an enumeration type lets the swapped operator
    // find a function another overload declares (`operator>(int, X)`).
    auto overloadable = [](const clang::Expr* operand) {
        auto type = operand->IgnoreUnlessSpelledInSource()->getType();
        return type->isRecordType() || type->isEnumeralType();
    };
    if(unit.lang_options().CPlusPlus && (overloadable(lhs) || overloadable(rhs))) {
        return;
    }
    auto left = effects_of(context, lhs);
    auto right = effects_of(context, rhs);
    // A write the other operand may read makes the order visible; `&&` and
    // `||` evaluate their right operand only as the left lets them.
    if((left.writes && !right.constant(rhs)) || (right.writes && !left.constant(lhs))) {
        return;
    }
    if(op->isLogicalOp() && (left.writes || right.writes || left.may_fail || right.may_fail)) {
        return;
    }

    auto lhs_range = editable_range(unit, lhs->getSourceRange());
    auto rhs_range = editable_range(unit, rhs->getSourceRange());
    auto op_range = editable_range(unit, op->getOperatorLoc());
    if(!lhs_range || !rhs_range || !op_range) {
        return;
    }
    auto content = unit.focus_file().content();
    auto text = [&](LocalSourceRange range) {
        return content.slice(range.begin, range.end).str();
    };
    // The left operand moves to the right, where an operator of its own
    // precedence would group the other way: `a + b + c` becomes
    // `c + (a + b)`.
    auto moved_left = text(*lhs_range);
    if(auto inner = written_operator(lhs); inner && precedence(*inner) == precedence(*swapped)) {
        moved_left = std::format("({})", moved_left);
    }
    auto moved_right = text(*rhs_range);
    // An operand moved beside text it would lex together with keeps a
    // space: punctuation (`+a +b` to `b ++a`), a name (`return(a)+b` to
    // `returnb+(a)`), a number's exponent (`a+0xe` to `0xe+a`).
    auto separate = [&](LocalSourceRange at, std::string& moved) {
        auto joins = [](char before, char after) {
            return pastes(before, after) || (clang::isAsciiIdentifierContinue(before) &&
                                             clang::isAsciiIdentifierContinue(after));
        };
        if(moved.empty()) {
            return;
        }
        if(at.begin != 0 && joins(content[at.begin - 1], moved.front())) {
            moved.insert(0, " ");
        }
        if(at.end < content.size()) {
            auto after = content[at.end];
            bool exponent = clang::isDigit(moved.front()) &&
                            llvm::StringRef("eEpP").contains(moved.back()) &&
                            (after == '+' || after == '-');
            if(joins(moved.back(), after) || exponent) {
                moved += ' ';
            }
        }
    };
    separate(*rhs_range, moved_left);
    separate(*lhs_range, moved_right);
    auto spelled = clang::BinaryOperator::getOpcodeStr(*swapped).str();
    std::vector<TextReplacement> edits{
        {*lhs_range, moved_right},
        {*op_range,  spelled    },
        {*rhs_range, moved_left },
    };
    if(*swapped == clang::BO_GT && in_template_arguments(*node)) {
        edits.front().text.insert(0, "(");
        edits.back().text += ")";
    }
    out.push_back(CodeAction{
        .title = std::format("Swap the operands of '{}'", op->getOpcodeStr()),
        .kind = action_kind::swap_operands,
        .edits = std::move(edits),
    });
}

}  // namespace clice::feature::action
