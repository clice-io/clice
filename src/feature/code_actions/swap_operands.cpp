module clice;

import :compile.compilation;
import :feature.code_actions.action;

namespace clice::feature::action {

namespace {

/// The operator `rhs op lhs` writes `lhs op rhs` with: the mirrored
/// relation, a commutative operator itself; none for an operator whose
/// operands do not commute (`-`, `<=>`), sequence (`,`, `&&`: `p && p->x`)
/// or assign.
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
        case clang::BO_Or: return op;
        default: return std::nullopt;
    }
}

/// Whether two operators bind equally tightly.
bool same_precedence(clang::BinaryOperatorKind a, clang::BinaryOperatorKind b) {
    using Op = clang::BinaryOperator;
    return a == b || (Op::isMultiplicativeOp(a) && Op::isMultiplicativeOp(b)) ||
           (Op::isAdditiveOp(a) && Op::isAdditiveOp(b)) || (Op::isShiftOp(a) && Op::isShiftOp(b)) ||
           (Op::isRelationalOp(a) && Op::isRelationalOp(b)) ||
           (Op::isEqualityOp(a) && Op::isEqualityOp(b));
}

}  // namespace

void swap_operands(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto& context = unit.context();
    // The innermost operator that swaps, up to the statement around it.
    const clang::BinaryOperator* op = nullptr;
    std::optional<clang::BinaryOperatorKind> swapped;
    for(const auto* node = &ctx.node; node && node->get<clang::Expr>(); node = node->parent) {
        op = node->get<clang::BinaryOperator>();
        swapped = op ? mirrored(op->getOpcode()) : std::nullopt;
        if(swapped) {
            break;
        }
    }
    // An operand with an effect, a call's included, makes the order of
    // evaluation visible.
    const auto* lhs = swapped ? op->getLHS() : nullptr;
    const auto* rhs = swapped ? op->getRHS() : nullptr;
    if(!swapped || op->containsErrors() || lhs->HasSideEffects(context) ||
       rhs->HasSideEffects(context)) {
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
    if(const auto* inner = llvm::dyn_cast<clang::BinaryOperator>(lhs->IgnoreImplicit());
       inner && same_precedence(inner->getOpcode(), *swapped)) {
        moved_left = std::format("({})", moved_left);
    }
    std::vector<TextReplacement> edits{
        {*lhs_range, text(*rhs_range)                                   },
        {*op_range,  clang::BinaryOperator::getOpcodeStr(*swapped).str()},
        {*rhs_range, moved_left                                         },
    };
    out.push_back(CodeAction{
        .title = std::format("Swap the operands of '{}'", op->getOpcodeStr()),
        .kind = action_kind::swap_operands,
        .edits = std::move(edits),
    });
}

}  // namespace clice::feature::action
