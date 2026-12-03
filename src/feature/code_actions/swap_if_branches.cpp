module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :syntax.lexical_scan;

namespace clice::feature::action {

namespace {

/// The text spelling `range`, its macro invocations taken whole; none
/// when an invocation produces more than the range, or the range lies in
/// a macro argument, which the macro may expand otherwise than once.
std::optional<LocalSourceRange> whole_text(CompilationUnit& unit, clang::SourceRange range) {
    auto focus = unit.focus_file();
    auto written = focus.written_range(range);
    if(!written || written != focus.produced_range(range)) {
        return std::nullopt;
    }
    return written;
}

/// The text of a branch: its statement through the `;` ending it.
std::optional<LocalSourceRange> branch_text(CompilationUnit& unit, const clang::Stmt* branch) {
    auto range = branch->getSourceRange();
    const auto* last = branch;
    while(const auto* next = trailing_statement(last)) {
        last = next;
    }
    if(!llvm::isa<clang::CompoundStmt, clang::NullStmt, clang::DeclStmt, clang::CXXTryStmt>(last)) {
        const auto& tokens = unit.focus_file().tokens();
        auto spanned = tokens.expanded(range);
        if(spanned.empty() || spanned.end() == tokens.expanded().end() ||
           spanned.end()->kind() != clang::tok::semi) {
            return std::nullopt;
        }
        range.setEnd(spanned.end()->location());
    }
    return whole_text(unit, range);
}

/// The text replacing `range`, which spells `condition`, with its
/// negation: a `!` dropped, a comparison of built-in operands turned into
/// its opposite, else the condition under a `!`, parenthesized unless it
/// binds tighter.
std::string negation(CompilationUnit& unit, const clang::Expr* condition, LocalSourceRange range) {
    auto content = unit.focus_file().content();
    auto text = content.substr(range.begin, range.length());
    const auto* written = condition->IgnoreUnlessSpelledInSource();
    if(const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(written);
       unary && unary->getOpcode() == clang::UO_LNot) {
        auto bang = editable_range(unit, unary->getOperatorLoc());
        if(bang && bang->begin == range.begin) {
            auto operand = text.drop_front(bang->length()).ltrim();
            // `!(a == b)` becomes `a == b`; `!(a = b)` keeps the parentheses
            // that tell the assignment is meant.
            if(const auto* paren =
                   llvm::dyn_cast<clang::ParenExpr>(unary->getSubExpr()->IgnoreImplicit())) {
                const auto* inner =
                    llvm::dyn_cast<clang::BinaryOperator>(paren->getSubExpr()->IgnoreImplicit());
                auto left = editable_range(unit, paren->getLParen());
                auto right = editable_range(unit, paren->getRParen());
                if(left && right && left->begin == range.end - operand.size() &&
                   right->end == range.end && !(inner && inner->isAssignmentOp())) {
                    operand = content.slice(left->end, right->begin).trim();
                }
            }
            return operand.str();
        }
    }
    // A comparison of operands a template still has to resolve may call
    // operators an instantiation lacks the opposite of.
    if(const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(written);
       binary && (binary->isEqualityOp() || binary->isRelationalOp()) &&
       !binary->getLHS()->isTypeDependent() && !binary->getRHS()->isTypeDependent()) {
        if(auto op = editable_range(unit, binary->getOperatorLoc())) {
            auto opposite = clang::BinaryOperator::getOpcodeStr(
                clang::BinaryOperator::negateComparisonOp(binary->getOpcode()));
            return (text.take_front(op->begin - range.begin) + opposite +
                    text.drop_front(op->end - range.begin))
                .str();
        }
    }
    bool binds_looser = llvm::isa<clang::BinaryOperator,
                                  clang::AbstractConditionalOperator,
                                  clang::CXXRewrittenBinaryOperator>(written);
    if(const auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(written)) {
        binds_looser = call->isInfixBinaryOp();
    }
    return binds_looser ? ("!(" + text + ")").str() : ("!" + text).str();
}

}  // namespace

void swap_if_branches(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    const auto* stmt = ctx.node.get<clang::IfStmt>();
    const auto* else_branch = stmt->getElse();
    // An `else if` chain has no single branch to swap with; an `else`
    // ending in an `if` of its own would take the `else` written after it;
    // `if consteval` has no condition; a declared condition cannot be
    // negated.
    if(!else_branch || llvm::isa<clang::IfStmt>(else_branch) || takes_else(else_branch) ||
       stmt->isConsteval() || stmt->getConditionVariable()) {
        return;
    }
    auto keyword = editable_range(unit, stmt->getIfLoc());
    auto right = editable_range(unit, stmt->getRParenLoc());
    auto else_keyword = editable_range(unit, stmt->getElseLoc());
    if(!keyword || !right || !else_keyword) {
        return;
    }
    auto at = ctx.selection.begin;
    if(!LocalSourceRange{keyword->begin, right->end}.touches(at) && !else_keyword->touches(at)) {
        return;
    }

    auto condition = whole_text(unit, stmt->getCond()->getSourceRange());
    auto then_text = branch_text(unit, stmt->getThen());
    auto else_text = branch_text(unit, else_branch);
    if(!condition || !then_text || !else_text) {
        return;
    }
    // A directive would move past the code of the other branch, which
    // other configurations compile otherwise.
    auto focus = unit.focus_file();
    if(ranges::any_of(focus.lexical().directives, [&](const LexicalInfo::Directive& directive) {
           return LocalSourceRange{keyword->begin, else_text->end}.contains(directive.range.begin);
       })) {
        return;
    }

    auto content = focus.content();
    auto spelled = [&](LocalSourceRange range) {
        return content.substr(range.begin, range.length()).str();
    };
    out.push_back(CodeAction{
        .title = "Swap if and else branches",
        .kind = action_kind::swap_if_branches,
        .edits =
            {
                    {*condition, negation(unit, stmt->getCond(), *condition)},
                    {*then_text, separated(content, *then_text, spelled(*else_text))},
                    {*else_text, separated(content, *else_text, spelled(*then_text))},
                    },
    });
}

}  // namespace clice::feature::action
