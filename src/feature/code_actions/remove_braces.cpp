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

/// Whether the head of a loop or an `if` declares something: the outermost
/// block of its body may not declare the name again.
bool declares_in_head(const clang::Stmt* statement) {
    if(const auto* if_stmt = llvm::dyn_cast<clang::IfStmt>(statement)) {
        return llvm::isa_and_present<clang::DeclStmt>(if_stmt->getInit()) ||
               if_stmt->getConditionVariable();
    }
    if(const auto* loop = llvm::dyn_cast<clang::ForStmt>(statement)) {
        return llvm::isa_and_present<clang::DeclStmt>(loop->getInit()) ||
               loop->getConditionVariable();
    }
    if(const auto* loop = llvm::dyn_cast<clang::WhileStmt>(statement)) {
        return loop->getConditionVariable();
    }
    return llvm::isa<clang::CXXForRangeStmt>(statement);
}

/// Whether a directive is the first code after `block`: an `else` another
/// configuration compiles there follows the block as much as one this
/// compile saw.
bool directive_follows(CompilationUnit& unit, const clang::CompoundStmt* block) {
    auto close = editable_range(unit, block->getRBracLoc());
    if(!close) {
        return false;
    }
    auto after = unit.focus_file().lexical().code_from(close->end);
    return after.begin() != after.end() && after.begin()->is_directive_hash();
}

/// Where the line splice ending the line before the one starting at `line`
/// begins: its `\`, or under `trigraphs` its `??/`; none when no splice
/// ends that line.
std::optional<std::uint32_t> splice_before(llvm::StringRef content,
                                           std::uint32_t line,
                                           bool trigraphs) {
    auto before = content.take_front(line);
    if(!before.consume_back("\n")) {
        return std::nullopt;
    }
    before = before.rtrim(" \t\v\f\r");
    if(before.ends_with("\\")) {
        return static_cast<std::uint32_t>(before.size() - 1);
    }
    if(trigraphs && before.ends_with("??/")) {
        return static_cast<std::uint32_t>(before.size() - 3);
    }
    return std::nullopt;
}

/// The text deleting `brace` takes along: its whole line when nothing
/// else is on it; the blanks around it when it ends its line; else the
/// blanks after it. The brace's line is that of its character, which a
/// line splice may part from the start of its token. A whole line takes
/// the splices continuing onto it along, which would otherwise join the
/// lines around it, and their lines when nothing else is on them.
LocalSourceRange brace_deletion(llvm::StringRef content, LocalSourceRange brace, bool trigraphs) {
    auto at = brace.end - 1;
    auto end = line_end(content, at);
    bool ends_line = content.slice(brace.end, end).trim().empty();
    if(ends_line && begins_line(content, at)) {
        auto begin = line_begin(content, at);
        while(auto splice = splice_before(content, begin, trigraphs)) {
            begin = *splice;
            if(!begins_line(content, begin)) {
                break;
            }
            begin = line_begin(content, begin);
        }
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
/// starting inside a token, a raw string's or a comment's, keeps its text,
/// and so does one a splice continues (a `\`, or a `??/` trigraph, ending
/// the line before), whose blanks part two tokens.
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
    bool trigraphs = unit.lang_options().Trigraphs;
    for(auto line = line_end(content, open.end); line < kept_until;
        line = line_end(content, line)) {
        auto token = lexical.token_at(line);
        if(splice_before(content, line, trigraphs) ||
           (token < lexical.tokens.size() && lexical.tokens[token].range.begin < line)) {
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

    const auto* if_stmt = llvm::dyn_cast<clang::IfStmt>(parent);
    bool branch =
        if_stmt || llvm::isa<clang::ForStmt, clang::WhileStmt, clang::CXXForRangeStmt>(parent);
    if(branch) {
        // The branches of `if consteval` must be blocks.
        if(if_stmt && if_stmt->isConsteval()) {
            return;
        }
        // A label closing the block labels nothing written: without the
        // brace, it would label what follows.
        const auto* single = block->body_front();
        const auto* last = llvm::dyn_cast<clang::NullStmt>(last_statement(single));
        const auto* nested = llvm::dyn_cast<clang::CompoundStmt>(single);
        if(block->size() != 1 ||
           llvm::isa<clang::DeclStmt, clang::NullStmt>(single->stripLabelLikeStatements()) ||
           (last && !written_semicolon(unit, last)) ||
           (nested && declares_in_scope(nested) && declares_in_head(parent)) ||
           (takes_else(single) && (else_follows(block, owner) || directive_follows(unit, block)))) {
            return;
        }
    } else {
        const clang::Stmt* member = block;
        const auto* list = owner;
        while(
            llvm::isa_and_present<clang::LabelStmt, clang::SwitchCase>(list->get<clang::Stmt>())) {
            member = list->get<clang::Stmt>();
            list = list->parent;
        }
        const auto* enclosing = list->get<clang::CompoundStmt>();
        if(!enclosing || declares_in_scope(block)) {
            return;
        }
        // A statement expression takes the value of its last statement.
        if(enclosing->body_back() == member && list->parent->get<clang::StmtExpr>()) {
            return;
        }
    }

    auto open = editable_range(unit, block->getLBracLoc());
    auto close = editable_range(unit, block->getRBracLoc());
    if(!open || !close) {
        return;
    }
    // A conditional inside may hold other statements than this compile
    // saw, and a pragma inside may not stand where a block did.
    auto focus = unit.focus_file();
    LocalSourceRange inside{open->end, close->begin};
    if(has_pragma_operator(unit, inside) ||
       ranges::any_of(focus.lexical().directives, [&](const LexicalInfo::Directive& directive) {
           return inside.contains(directive.range.begin);
       })) {
        return;
    }

    auto content = focus.content();
    bool trigraphs = unit.lang_options().Trigraphs;
    auto opening = brace_deletion(content, *open, trigraphs);
    auto closing = brace_deletion(content, *close, trigraphs);
    std::vector<TextReplacement> edits = {
        {opening, separated(unit, opening, "")}
    };
    if(llvm::isa<clang::CompoundStmt>(parent)) {
        dedent(unit, *open, closing.begin, edits);
    }
    edits.push_back({closing, separated(unit, closing, "")});
    out.push_back(CodeAction{
        .title = "Remove braces",
        .kind = action_kind::remove_braces,
        .edits = std::move(edits),
    });
}

}  // namespace clice::feature::action
