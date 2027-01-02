module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :feature.code_actions.body;
import :support.text;

namespace clice::feature::action {

namespace {

/// Whether a variable holding `expr` says more than `expr`: a name, an
/// assignment, a braced list and what a variable or a statement takes
/// whole stay as written.
bool worth_extracting(const Body& body, const clang::Expr* expr) {
    if(expr->getType().isNull() || expr->getType()->isVoidType() || expr->hasPlaceholderType() ||
       expr->isInstantiationDependent() || expr->containsErrors() || expr->isXValue()) {
        return false;
    }
    const auto* bare = expr->IgnoreParens();
    if(llvm::isa<clang::DeclRefExpr, clang::InitListExpr>(bare)) {
        return false;
    }
    if(auto* member = llvm::dyn_cast<clang::MemberExpr>(bare);
       member && member->isImplicitAccess()) {
        return false;
    }
    if(auto* op = llvm::dyn_cast<clang::BinaryOperator>(bare); op && op->isAssignmentOp()) {
        return false;
    }
    if(auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(bare);
       call && clang::CXXOperatorCallExpr::isAssignmentOp(call->getOperator())) {
        return false;
    }
    const auto* parent = body.parent(body.outer_implicit(expr));
    return parent && !llvm::isa<clang::CompoundStmt, clang::DeclStmt>(parent);
}

/// Whether the class prvalue `expr` is consumed as an rvalue — it
/// initializes an object or binds an rvalue reference — rather than bound
/// to a reference to const or used through a member.
bool moved(const Body& body, const clang::Expr* expr) {
    for(const clang::Stmt* node = expr;;) {
        const auto* parent = body.parent(node);
        if(auto* temporary = llvm::dyn_cast_or_null<clang::MaterializeTemporaryExpr>(parent)) {
            return !temporary->isBoundToLvalueReference() &&
                   !llvm::isa_and_present<clang::MemberExpr>(
                       body.parent(body.outer_implicit(temporary)));
        }
        if(!llvm::isa_and_present<clang::ImplicitCastExpr,
                                  clang::FullExpr,
                                  clang::CXXBindTemporaryExpr,
                                  clang::ParenExpr>(parent)) {
            return true;
        }
        node = parent;
    }
}

/// Whether `expr`'s value is read where it stands: the lvalue converted to
/// its value, or an array or a function to a pointer.
bool read(const Body& body, const clang::Expr* expr) {
    auto* cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(body.parent(expr));
    return cast && (cast->getCastKind() == clang::CK_LValueToRValue ||
                    cast->getCastKind() == clang::CK_ArrayToPointerDecay ||
                    cast->getCastKind() == clang::CK_FunctionToPointerDecay);
}

/// How the variable stands in for the expression: the declaration,
/// before ` = `, and whether a use moves from it.
struct Declaration {
    std::string head;
    bool moves = false;
};

/// The declaration of a variable `name` each use of which can replace
/// `expr`: in C++, a reference to what an lvalue designates and a copy of
/// a prvalue; in C, which has no references, a copy of what is only read.
std::optional<Declaration> declaration(CompilationUnit& unit,
                                       const Body& body,
                                       const clang::Expr* expr,
                                       const clang::DeclContext* from,
                                       clang::SourceLocation at,
                                       llvm::StringRef name) {
    if(!unit.lang_options().CPlusPlus) {
        if(expr->isGLValue() && !read(body, expr)) {
            return std::nullopt;
        }
        auto type = expr->isGLValue() ? llvm::cast<clang::Expr>(body.parent(expr))->getType()
                                      : expr->getType();
        auto head = type_name(unit.context(), type.getUnqualifiedType(), from, at, name);
        if(!head) {
            return std::nullopt;
        }
        return Declaration{.head = std::move(*head)};
    }
    if(expr->isLValue()) {
        // A reference cannot bind a bit-field: only its value can be kept.
        if(expr->refersToBitField()) {
            if(!read(body, expr)) {
                return std::nullopt;
            }
            return Declaration{.head = std::format("auto {}", name)};
        }
        return Declaration{.head = std::format("auto& {}", name)};
    }
    return Declaration{.head = std::format("auto {}", name),
                       .moves = expr->getType()->getAsCXXRecordDecl() && moved(body, expr)};
}

bool has_jump_target(const clang::Stmt* stmt, bool own_switch) {
    if(llvm::isa<clang::LabelStmt>(stmt) || (!own_switch && llvm::isa<clang::SwitchCase>(stmt))) {
        return true;
    }
    bool in_switch = own_switch || llvm::isa<clang::SwitchStmt>(stmt);
    for(const auto* child: stmt->children()) {
        if(child && !llvm::isa<clang::LambdaExpr>(child) && has_jump_target(child, in_switch)) {
            return true;
        }
    }
    return false;
}

/// Whether a jump from elsewhere may land among the statements of `block`
/// from `statement` on, past a declaration placed before it: at a label,
/// or a `case` of a switch around them.
bool entered_by_jump(const clang::CompoundStmt* block, const clang::Stmt* statement) {
    auto statements = block->body();
    for(const auto* next: llvm::make_range(ranges::find(statements, statement), statements.end())) {
        if(has_jump_target(next, false)) {
            return true;
        }
    }
    return false;
}

/// Whether the variables `expr` names are declared before `statement`, or
/// within `expr` itself.
bool declared_before(CompilationUnit& unit, const clang::Expr* expr, const clang::Stmt* statement) {
    auto inside = [&](clang::SourceLocation location, clang::SourceRange outer) {
        return !unit.before(location, outer.getBegin()) && !unit.before(outer.getEnd(), location);
    };
    bool before = true;
    Body::for_each_expr(expr, [&](const clang::Expr* node) {
        if(auto* name = llvm::dyn_cast<clang::DeclRefExpr>(node)) {
            auto location = name->getDecl()->getLocation();
            before &= !inside(location, statement->getSourceRange()) ||
                      inside(location, expr->getSourceRange());
        }
    });
    return before;
}

/// Where the declaration goes: right before the statement, on its own
/// line with the statement's indentation when the statement begins its
/// line. Nullopt when the block's brace or the statement is not written
/// in the focus file.
std::optional<TextReplacement> placed_before(CompilationUnit& unit,
                                             const clang::CompoundStmt* block,
                                             const clang::Stmt* statement,
                                             llvm::StringRef declaration) {
    auto focus = unit.focus_file();
    auto brace = editable_range(unit, block->getLBracLoc());
    auto range = focus.produced_range(statement->getSourceRange());
    if(!brace || !range || range->begin < brace->end) {
        return std::nullopt;
    }
    auto content = focus.content();
    if(begins_line(content, range->begin)) {
        auto offset = line_begin(content, range->begin);
        return TextReplacement{
            {offset, offset},
            std::format("{}{}\n", line_indent(content, range->begin), declaration)
        };
    }
    return TextReplacement{
        {range->begin, range->begin},
        std::format("{} ", declaration)
    };
}

void find_occurrences(const clang::ASTContext& context,
                      const clang::Stmt* stmt,
                      clang::Stmt::StmtClass kind,
                      const llvm::FoldingSetNodeID& profile,
                      std::vector<const clang::Expr*>& found) {
    if(llvm::isa<clang::LambdaExpr>(stmt)) {
        return;
    }
    if(auto* other = llvm::dyn_cast<clang::Expr>(stmt); other && other->getStmtClass() == kind) {
        llvm::FoldingSetNodeID id;
        other->Profile(id, context, true);
        if(id == profile) {
            found.push_back(other);
            return;
        }
    }
    for(const auto* child: stmt->children()) {
        if(child) {
            find_occurrences(context, child, kind, profile, found);
        }
    }
}

/// Each expression under `block` equal to `expr`, in source order, outside
/// the lambdas there; nullopt when one lies in text a macro writes.
std::optional<std::vector<const clang::Expr*>> occurrences(CompilationUnit& unit,
                                                           const Body& body,
                                                           const clang::CompoundStmt* block,
                                                           const clang::Expr* expr) {
    auto& context = unit.context();
    llvm::FoldingSetNodeID profile;
    expr->Profile(profile, context, true);
    std::vector<const clang::Expr*> found;
    find_occurrences(context, block, expr->getStmtClass(), profile, found);
    if(!ranges::all_of(found, [&](const clang::Expr* other) {
           return replaceable_range(unit, body, other).has_value();
       })) {
        return std::nullopt;
    }
    return found;
}

struct Builder {
    /// The variable takes the text of the occurrence it is declared before.
    std::optional<std::vector<TextReplacement>> edits(llvm::ArrayRef<const clang::Expr*> replaced,
                                                      const clang::Stmt* first) const {
        auto content = unit.focus_file().content();
        auto source = *replaceable_range(unit, body, replaced.front());
        auto text = content.substr(source.begin, source.length());
        auto line =
            std::format("{} = {};", declared.head, comma ? std::format("({})", text) : text.str());
        auto insertion = placed_before(unit, block, first, line);
        if(!insertion) {
            return std::nullopt;
        }
        std::vector<TextReplacement> result;
        if(auto include = declared.moves ? utility_include(unit, at) : std::nullopt) {
            result.push_back(std::move(*include));
        }
        result.push_back(std::move(*insertion));
        auto use = declared.moves ? std::format("std::move({})", name) : name.str();
        for(const auto* occurrence: replaced) {
            auto written = replaceable_range(unit, body, occurrence);
            result.push_back({*written, separated(unit, *written, use)});
        }
        return result;
    }

    CompilationUnit& unit;
    const Body& body;
    const clang::CompoundStmt* block;
    const Declaration& declared;
    llvm::StringRef name;
    clang::SourceLocation at;
    bool comma = false;
};

}  // namespace

void extract_variable(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    const auto& options = unit.lang_options();
    const auto* expr = ctx.node.get<clang::Expr>();
    // A cursor tells no extent; Objective-C has the reading features alone.
    if(!expr || ctx.selection.length() == 0 || options.ObjC ||
       (options.CPlusPlus && !options.CPlusPlus11)) {
        return;
    }
    const auto* context_decl = &ctx.node.decl_context();
    const auto* function = outermost_function(context_decl);
    if(!function || !function->getBody()) {
        return;
    }
    Body body(function->getBody());
    if(!worth_extracting(body, expr)) {
        return;
    }
    auto hoisting = body.hoisting(expr);
    if(!hoisting || entered_by_jump(hoisting->block, hoisting->statement) ||
       !declared_before(unit, expr, hoisting->statement)) {
        return;
    }
    auto range = replaceable_range(unit, body, expr);
    if(!range || !ctx.selection.contains(*range)) {
        return;
    }

    auto focus = unit.focus_file();
    auto scope = focus.written_range(function->getSourceRange());
    if(!scope) {
        return;
    }
    auto name = fresh_name(unit, "extracted", *scope);
    auto at = hoisting->statement->getBeginLoc();
    auto declared = declaration(unit, body, expr, context_decl, at, name);
    if(!declared) {
        return;
    }
    auto* op = llvm::dyn_cast<clang::BinaryOperator>(expr);
    auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(expr);
    Builder builder{
        .unit = unit,
        .body = body,
        .block = hoisting->block,
        .declared = *declared,
        .name = name,
        .at = at,
        .comma = (op && op->isCommaOp()) || (call && call->getOperator() == clang::OO_Comma),
    };

    if(auto single = builder.edits(llvm::ArrayRef(expr), hoisting->statement)) {
        out.push_back(CodeAction{
            .title = std::format("Extract into variable '{}'", name),
            .kind = action_kind::extract_variable,
            .edits = std::move(*single),
        });
    }

    // A copy is offered for the occurrences read alone, a variable moved
    // from for one occurrence alone.
    bool copies = !options.CPlusPlus || expr->refersToBitField();
    if(declared->moves || expr->HasSideEffects(unit.context())) {
        return;
    }
    auto found = occurrences(unit, body, hoisting->block, expr);
    if(!found || found->size() < 2 ||
       !body.unchanged(expr,
                       body.statements(hoisting->block, found->front(), found->back()),
                       *found) ||
       (copies && expr->isGLValue() && !ranges::all_of(*found, [&](const clang::Expr* occurrence) {
            return read(body, occurrence);
        }))) {
        return;
    }
    auto first = body.hoisting(found->front());
    if(!first || first->block != hoisting->block ||
       entered_by_jump(hoisting->block, first->statement) ||
       !declared_before(unit, found->front(), first->statement)) {
        return;
    }
    if(auto all = builder.edits(*found, first->statement)) {
        out.push_back(CodeAction{
            .title = std::format("Extract {} occurrences into variable '{}'", found->size(), name),
            .kind = action_kind::extract_variable,
            .edits = std::move(*all),
        });
    }
}

}  // namespace clice::feature::action
