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
    const auto* last = last_statement(branch);
    if(const auto* empty = llvm::dyn_cast<clang::NullStmt>(last)) {
        if(!written_semicolon(unit, empty)) {
            return std::nullopt;
        }
    } else if(!llvm::isa<clang::CompoundStmt, clang::DeclStmt, clang::CXXTryStmt>(last)) {
        const auto& tokens = unit.focus_file().tokens();
        auto spanned = tokens.expanded(range);
        auto stream = tokens.expanded();
        if(spanned.empty() || spanned.end() == stream.end() ||
           spanned.end()->kind() != clang::tok::semi) {
            return std::nullopt;
        }
        range.setEnd(spanned.end()->location());
    }
    return whole_text(unit, range);
}

/// Whether the conditional blocks the directives in `range` open close in
/// it too, and those they close open in it.
bool keeps_conditionals(const LexicalInfo& lexical, LocalSourceRange range) {
    using enum LexicalInfo::Directive::Kind;
    std::size_t opened = 0;
    std::size_t closed = 0;
    for(const auto& directive: lexical.directives) {
        if(!range.contains(directive.range.begin)) {
            continue;
        }
        if(directive.kind == If) {
            opened += 1;
        } else if(directive.kind == Else || directive.kind == EndIf) {
            if(directive.opening == LexicalInfo::none ||
               !range.contains(lexical.directives[directive.opening].range.begin)) {
                return false;
            }
            closed += directive.kind == EndIf ? 1 : 0;
        }
    }
    return opened == closed;
}

/// The text replacing `range`, which spells `condition`, with its
/// negation: a `!` dropped, a comparison of built-in operands turned into
/// its opposite (but `<` and the like of floating values, which a NaN makes
/// neither), else the condition under a `!`, parenthesized unless it binds
/// tighter.
std::string negation(CompilationUnit& unit, const clang::Expr* condition, LocalSourceRange range) {
    auto content = unit.focus_file().content();
    auto text = content.substr(range.begin, range.length());
    const auto* written = condition->IgnoreUnlessSpelledInSource();
    // In a template, `!x` of a dependent `x` may call an `operator!` an
    // instantiation picks.
    if(const auto* unary = llvm::dyn_cast<clang::UnaryOperator>(written);
       unary && unary->getOpcode() == clang::UO_LNot && !unary->getSubExpr()->isTypeDependent()) {
        auto bang = editable_range(unit, unary->getOperatorLoc());
        if(bang && bang->begin == range.begin) {
            auto operand = text.drop_front(bang->length()).ltrim();
            // `!(a == b)` becomes `a == b`; `!(a = b)` keeps the parentheses
            // that tell the assignment is meant, and that keep `T(x) = y`,
            // also before a comma, from reading as a declaration.
            if(const auto* paren =
                   llvm::dyn_cast<clang::ParenExpr>(unary->getSubExpr()->IgnoreImplicit())) {
                auto left = editable_range(unit, paren->getLParen());
                auto right = editable_range(unit, paren->getRParen());
                const auto* inner = paren->getSubExpr()->IgnoreImplicit();
                bool assigns = false;
                if(const auto* builtin = llvm::dyn_cast<clang::BinaryOperator>(inner)) {
                    assigns = builtin->isAssignmentOp() || builtin->isCommaOp();
                } else if(const auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(inner)) {
                    assigns = call->isAssignmentOp() || call->getOperator() == clang::OO_Comma;
                }
                if(left && right && left->begin == range.end - operand.size() &&
                   right->end == range.end && !assigns) {
                    // A line comment inside keeps its line break.
                    operand = content.slice(left->end, right->begin).trim(" \t");
                }
            }
            return operand.str();
        }
    }
    if(const auto* binary = llvm::dyn_cast<clang::BinaryOperator>(written);
       binary && (binary->isEqualityOp() || binary->isRelationalOp()) &&
       !binary->getLHS()->isTypeDependent() && !binary->getRHS()->isTypeDependent() &&
       (binary->isEqualityOp() || !binary->getLHS()->getType()->isFloatingType())) {
        if(auto op = editable_range(unit, binary->getOperatorLoc())) {
            // `>=` turned `<` before `::` would make the digraph `<:`.
            auto opposite =
                separated(unit,
                          *op,
                          clang::BinaryOperator::getOpcodeStr(
                              clang::BinaryOperator::negateComparisonOp(binary->getOpcode()))
                              .str());
            return (text.take_front(op->begin - range.begin) + opposite +
                    text.drop_front(op->end - range.begin))
                .str();
        }
    }
    // LIMITATION: the negation trusts the operators it writes to negate what
    // they replace: a `!` before a condition of class type calls the class's
    // own `operator!`, and the opposite of a comparison of enums, or of
    // classes converted to built-in types, calls a user-declared opposite
    // operator when there is one. One that is not the negation runs the
    // swapped branches in other cases than before.
    bool binds_looser = llvm::isa<clang::BinaryOperator,
                                  clang::AbstractConditionalOperator,
                                  clang::CXXRewrittenBinaryOperator,
                                  clang::CXXThrowExpr,
                                  clang::CoyieldExpr>(written);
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
    auto left = editable_range(unit, stmt->getLParenLoc());
    auto right = editable_range(unit, stmt->getRParenLoc());
    auto else_keyword = editable_range(unit, stmt->getElseLoc());
    if(!keyword || !left || !right || !else_keyword) {
        return;
    }
    auto at = ctx.selection.begin;
    if(!LocalSourceRange{keyword->begin, right->end}.touches(at) && !else_keyword->touches(at)) {
        return;
    }

    auto focus = unit.focus_file();
    auto condition = whole_text(unit, stmt->getCond()->getSourceRange());
    auto then_text = branch_text(unit, stmt->getThen());
    auto else_text = branch_text(unit, else_branch);
    if(!condition || !then_text || !else_text || condition->begin < left->end ||
       condition->end > right->begin || then_text->begin < right->end ||
       then_text->end > else_keyword->begin || else_text->begin < else_keyword->end) {
        return;
    }
    // Each branch carries the conditionals inside it along; one between the
    // branches, or one whose block the other branch closes, would change
    // what other configurations compile. Any other directive, or a pragma
    // operator, would move past the code of the other branch: a macro
    // defined in one branch and used in the other.
    // LIMITATION: a pragma operator in a conditional block this compile
    // skipped goes unseen: it moves with its branch, past the code of the
    // other, in the configurations that compile it.
    const auto& lexical = focus.lexical();
    if(ranges::any_of(lexical.directives,
                      [&](const LexicalInfo::Directive& directive) {
                          using enum LexicalInfo::Directive::Kind;
                          auto offset = directive.range.begin;
                          bool conditional =
                              ranges::contains(std::array{If, Else, EndIf}, directive.kind);
                          return keyword->begin <= offset && offset < else_text->end &&
                                 (!conditional ||
                                  (!then_text->contains(offset) && !else_text->contains(offset)));
                      }) ||
       !keeps_conditionals(lexical, *then_text) || !keeps_conditionals(lexical, *else_text) ||
       has_pragma_operator(unit, {keyword->begin, else_text->end})) {
        return;
    }

    // LIMITATION: `__COUNTER__` and `__LINE__` in a moved branch expand to
    // the values of its new place; code reading them as data sees others.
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
                    {*then_text, separated(unit, *then_text, spelled(*else_text))},
                    {*else_text, separated(unit, *else_text, spelled(*then_text))},
                    },
    });
}

}  // namespace clice::feature::action
