module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :semantic.selection;
import :support.text;
import :syntax.lexical_scan;

namespace clice::feature::action {

namespace {

/// The block the tokens of the anchored node choose: the block itself on
/// its braces, a loop's body on the loop's own tokens, an `if`'s first
/// branch on its `if` and parentheses and its second on its `else`.
const clang::Stmt* chosen_block(const Context& ctx) {
    const auto* stmt = ctx.node.get<clang::Stmt>();
    if(llvm::isa<clang::CompoundStmt>(stmt)) {
        return stmt;
    }
    if(const auto* if_stmt = llvm::dyn_cast<clang::IfStmt>(stmt)) {
        if(const auto* else_branch = if_stmt->getElse()) {
            auto keyword = ctx.unit.focus_file().offset(if_stmt->getElseLoc());
            if(keyword && ctx.selection.begin >= *keyword) {
                return else_branch;
            }
        }
        return if_stmt->getThen();
    }
    if(const auto* loop = llvm::dyn_cast<clang::ForStmt>(stmt)) {
        return loop->getBody();
    }
    if(const auto* loop = llvm::dyn_cast<clang::WhileStmt>(stmt)) {
        return loop->getBody();
    }
    if(const auto* loop = llvm::dyn_cast<clang::CXXForRangeStmt>(stmt)) {
        return loop->getBody();
    }
    return nullptr;
}

/// Whether an `else` follows `child`, a statement of `parent`: it ends the
/// first branch of an `if` that has an `else`, directly or through the
/// statements it ends.
bool else_follows(const clang::Stmt* child, const SelectionTree::Node* parent) {
    for(; parent; parent = parent->parent) {
        const auto* stmt = parent->get<clang::Stmt>();
        if(!stmt) {
            return false;
        }
        if(const auto* if_stmt = llvm::dyn_cast<clang::IfStmt>(stmt);
           if_stmt && if_stmt->getThen() == child && if_stmt->getElse()) {
            return true;
        }
        if(trailing_statement(stmt) != child) {
            return false;
        }
        child = stmt;
    }
    return false;
}

/// The text deleting `brace` takes along: its whole line when nothing
/// else is on it; the blanks around it when it ends its line; else the
/// blanks after it.
LocalSourceRange brace_deletion(llvm::StringRef content, LocalSourceRange brace) {
    auto begin = line_begin(content, brace.begin);
    auto end = line_end(content, brace.begin);
    bool ends_line = content.slice(brace.end, end).trim().empty();
    if(ends_line && begins_line(content, brace.begin)) {
        return {begin, end};
    }
    auto after = content.drop_front(brace.end);
    auto blanks = static_cast<std::uint32_t>(after.size() - after.ltrim(" \t").size());
    if(ends_line) {
        auto before = content.take_front(brace.begin).rtrim(" \t");
        return {static_cast<std::uint32_t>(before.size()), brace.end + blanks};
    }
    return {brace.begin, brace.end + blanks};
}

/// The edits moving the lines after the block's `open` brace, up to
/// `kept_until`, out by the indentation its first statement has over the
/// brace's line; none when that statement shares the brace's line. A line
/// starting inside a token, a raw string's or a comment's, keeps its text.
void dedent(CompilationUnit& unit,
            LocalSourceRange open,
            std::uint32_t kept_until,
            std::vector<TextReplacement>& edits) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    const auto& lexical = focus.lexical();
    auto first = (*lexical.code_from(open.end).begin()).range.begin;
    if(!begins_line(content, first)) {
        return;
    }
    auto outer = line_indent(content, open.begin);
    auto inner = line_indent(content, first);
    if(inner.size() <= outer.size() || !inner.starts_with(outer)) {
        return;
    }
    auto extra = static_cast<std::uint32_t>(inner.size() - outer.size());
    for(auto line = line_end(content, open.end); line < kept_until;
        line = line_end(content, line)) {
        auto token = lexical.token_at(line);
        if(token < lexical.tokens.size() && lexical.tokens[token].range.begin < line) {
            continue;
        }
        if(content.drop_front(line).starts_with(inner)) {
            auto at = line + static_cast<std::uint32_t>(outer.size());
            edits.push_back({
                {at, at + extra},
                ""
            });
        }
    }
}

}  // namespace

void remove_braces(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    const auto* block = llvm::dyn_cast_if_present<clang::CompoundStmt>(chosen_block(ctx));
    if(!block || block->body_empty()) {
        return;
    }
    const auto* owner = block == ctx.node.get<clang::Stmt>() ? ctx.node.parent : &ctx.node;
    const auto* parent = owner->get<clang::Stmt>();
    if(!parent) {
        return;
    }

    if(llvm::isa<clang::IfStmt, clang::ForStmt, clang::WhileStmt, clang::CXXForRangeStmt>(parent)) {
        // The branches of `if consteval` must be blocks.
        const auto* if_stmt = llvm::dyn_cast<clang::IfStmt>(parent);
        const auto* single = block->body_front();
        if((if_stmt && if_stmt->isConsteval()) || block->size() != 1 ||
           llvm::isa<clang::DeclStmt, clang::NullStmt>(single) ||
           (takes_else(single) && else_follows(block, owner))) {
            return;
        }
    } else {
        const auto* list = owner;
        while(
            llvm::isa_and_present<clang::LabelStmt, clang::SwitchCase>(list->get<clang::Stmt>())) {
            list = list->parent;
        }
        if(!list->get<clang::CompoundStmt>() || declares_in_scope(block)) {
            return;
        }
    }

    auto open = editable_range(unit, block->getLBracLoc());
    auto close = editable_range(unit, block->getRBracLoc());
    if(!open || !close) {
        return;
    }
    // A conditional inside may hold other statements than this compile
    // saw.
    auto focus = unit.focus_file();
    if(ranges::any_of(focus.lexical().directives, [&](const LexicalInfo::Directive& directive) {
           return LocalSourceRange{open->end, close->begin}.contains(directive.range.begin);
       })) {
        return;
    }

    auto content = focus.content();
    auto opening = brace_deletion(content, *open);
    auto closing = brace_deletion(content, *close);
    std::vector<TextReplacement> edits = {
        {opening, separated(content, opening, "")}
    };
    if(llvm::isa<clang::CompoundStmt>(parent)) {
        dedent(unit, *open, closing.begin, edits);
    }
    edits.push_back({closing, separated(content, closing, "")});
    out.push_back(CodeAction{
        .title = "Remove braces",
        .kind = action_kind::remove_braces,
        .edits = std::move(edits),
    });
}

}  // namespace clice::feature::action
