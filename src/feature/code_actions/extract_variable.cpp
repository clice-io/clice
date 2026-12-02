module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :feature.code_actions.body;
import :support.text;

namespace clice::feature::action {

namespace {

/// The outermost of the nodes clang wraps an operand in — conversions,
/// temporaries, the cleanups of a full expression — `expr` itself when
/// none does.
const clang::Expr* outer_implicit(const Body& body, const clang::Expr* expr) {
    while(auto* parent = llvm::dyn_cast_or_null<clang::Expr>(body.parent(expr))) {
        if(!llvm::isa<clang::ImplicitCastExpr,
                      clang::FullExpr,
                      clang::MaterializeTemporaryExpr,
                      clang::CXXBindTemporaryExpr>(parent)) {
            break;
        }
        expr = parent;
    }
    return expr;
}

/// Whether a variable holding `expr` says more than `expr`: a name, an
/// assignment, a braced list or what a variable or a statement takes
/// whole stays as written.
bool worth_extracting(const Body& body, const clang::Expr* expr) {
    if(expr->getType().isNull() || expr->getType()->isVoidType() ||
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
    const auto* parent = body.parent(outer_implicit(body, expr));
    return parent && !llvm::isa<clang::CompoundStmt, clang::DeclStmt>(parent);
}

/// How the variable stands in for the expression: the declaration,
/// before ` = `, and whether a use moves from it.
struct Declaration {
    std::string head;
    bool moves = false;
};

/// Whether the prvalue `expr` of class type is consumed as an rvalue: it
/// initializes an object, binds a reference to an rvalue, or calls a
/// member function only an rvalue calls. A named variable in its place
/// is then moved from.
bool consumed_as_rvalue(const Body& body, const clang::Expr* expr) {
    for(const auto* node = expr; node;) {
        const auto* parent = body.parent(node);
        if(auto* temporary = llvm::dyn_cast_or_null<clang::MaterializeTemporaryExpr>(parent)) {
            if(temporary->isBoundToLvalueReference()) {
                return false;
            }
            auto* member = llvm::dyn_cast_or_null<clang::MemberExpr>(
                body.parent(outer_implicit(body, temporary)));
            if(!member) {
                return true;
            }
            auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(member->getMemberDecl());
            return method && method->getRefQualifier() == clang::RQ_RValue;
        }
        if(!llvm::isa_and_present<clang::ImplicitCastExpr,
                                  clang::FullExpr,
                                  clang::CXXBindTemporaryExpr,
                                  clang::ParenExpr>(parent)) {
            return true;
        }
        node = llvm::cast<clang::Expr>(parent);
    }
    return true;
}

/// The declaration of a variable `name` holding `expr` that each use of
/// it can replace `expr` with: in C++, a reference to what an lvalue
/// designates and a copy of a prvalue, moved from where the prvalue was
/// consumed as an rvalue; in C, which has no references, a copy of what
/// is only read.
std::optional<Declaration> declaration(CompilationUnit& unit,
                                       const Body& body,
                                       const clang::Expr* expr,
                                       const clang::DeclContext* from,
                                       clang::SourceLocation at,
                                       llvm::StringRef name) {
    auto& context = unit.context();
    const auto& options = unit.lang_options();
    auto* cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(body.parent(expr));
    bool read = cast && (cast->getCastKind() == clang::CK_LValueToRValue ||
                         cast->getCastKind() == clang::CK_ArrayToPointerDecay ||
                         cast->getCastKind() == clang::CK_FunctionToPointerDecay);
    if(!options.CPlusPlus) {
        if(expr->isGLValue() && !read) {
            return std::nullopt;
        }
        auto type = expr->isGLValue() ? cast->getType() : expr->getType();
        auto head = type_name(context, type.getUnqualifiedType(), from, at, name);
        if(!head) {
            return std::nullopt;
        }
        return Declaration{.head = std::move(*head)};
    }
    if(expr->isLValue()) {
        // A reference cannot bind a bit-field: only its value can be kept.
        if(expr->refersToBitField()) {
            if(!read) {
                return std::nullopt;
            }
            return Declaration{.head = std::format("auto {}", name)};
        }
        return Declaration{.head = std::format("auto& {}", name)};
    }
    auto type = expr->getType();
    if(type->isArrayType()) {
        return std::nullopt;
    }
    auto* record = type->getAsCXXRecordDecl();
    if(!record) {
        return Declaration{.head = std::format("auto {}", name)};
    }
    // Before C++17 the copy into the variable needs a constructor.
    if(!options.CPlusPlus17 && !type.isTriviallyCopyableType(context)) {
        return std::nullopt;
    }
    // A copy of what copies trivially is as good as a move.
    return Declaration{
        .head = std::format("auto {}", name),
        .moves = !type.isTriviallyCopyableType(context) && consumed_as_rvalue(body, expr),
    };
}

/// Whether a declaration placed right before `statement` of `block` is
/// reached by whatever runs the code after it: nothing jumps past it to a
/// label further on, nor to a `case` of a switch the block is the body of.
bool reached(const Body& body, const clang::CompoundStmt* block, const clang::Stmt* statement) {
    if(llvm::isa_and_present<clang::SwitchStmt>(body.parent(block))) {
        return false;
    }
    bool labeled = false;
    auto find = [&](this auto& self, const clang::Stmt* stmt) -> void {
        if(llvm::isa<clang::LabelStmt>(stmt)) {
            labeled = true;
        }
        for(const auto* child: stmt->children()) {
            if(child && !llvm::isa<clang::LambdaExpr>(child)) {
                self(child);
            }
        }
    };
    bool after = false;
    for(const auto* child: block->body()) {
        after |= child == statement;
        if(after) {
            find(child);
        }
    }
    return !labeled;
}

/// Where the declaration goes: right before the statement, on its own
/// line with the statement's indentation when the statement begins its
/// line. Nullopt when the block or the statement is not written in the
/// focus file, or a macro writing the statement writes the one before it
/// too.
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
    const clang::Stmt* previous = nullptr;
    for(const auto* child: block->body()) {
        if(child == statement) {
            break;
        }
        previous = child;
    }
    if(previous) {
        auto end = focus.produced_range(previous->getSourceRange());
        if(!end || end->end > range->begin) {
            return std::nullopt;
        }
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

/// Each expression under `block` equal to `expr`, in source order, outside
/// the lambdas there; nullopt when one lies where a variable cannot stand
/// in for it: in an operand that is not evaluated, or one a macro writes.
std::optional<std::vector<const clang::Expr*>> occurrences(CompilationUnit& unit,
                                                           const clang::CompoundStmt* block,
                                                           const clang::Expr* expr) {
    auto& context = unit.context();
    llvm::FoldingSetNodeID profile;
    expr->Profile(profile, context, true);
    std::vector<const clang::Expr*> found;
    bool replaceable = true;
    auto search = [&](this auto& self, const clang::Stmt* stmt, bool evaluated) -> void {
        if(llvm::isa<clang::LambdaExpr>(stmt)) {
            return;
        }
        if(auto* other = llvm::dyn_cast<clang::Expr>(stmt);
           other && other->getStmtClass() == expr->getStmtClass()) {
            llvm::FoldingSetNodeID id;
            other->Profile(id, context, true);
            if(id == profile) {
                replaceable &= evaluated;
                found.push_back(other);
                return;
            }
        }
        evaluated &= !llvm::isa<clang::UnaryExprOrTypeTraitExpr,
                                clang::CXXNoexceptExpr,
                                clang::CXXTypeidExpr,
                                clang::RequiresExpr,
                                clang::GenericSelectionExpr,
                                clang::ConstantExpr>(stmt);
        for(const auto* child: stmt->children()) {
            if(child) {
                self(child, evaluated);
            }
        }
    };
    search(block, true);
    for(const auto* other: found) {
        replaceable &= replaceable_range(unit, other, block).has_value();
    }
    if(!replaceable) {
        return std::nullopt;
    }
    return found;
}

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
    auto hoisting = body.hoisting(unit.context(), expr);
    if(!hoisting || !reached(body, hoisting->block, hoisting->statement)) {
        return;
    }
    auto range = replaceable_range(unit, expr, hoisting->statement);
    if(!range || !ctx.selection.contains(*range)) {
        return;
    }
    // What it names must be declared before the statement.
    auto statement_range = hoisting->statement->getSourceRange();
    auto expr_range = expr->getSourceRange();
    bool in_scope = true;
    Body::for_each_expr(expr, [&](const clang::Expr* node) {
        auto* name = llvm::dyn_cast<clang::DeclRefExpr>(node);
        if(!name) {
            return;
        }
        auto location = name->getDecl()->getLocation();
        auto inside = [&](clang::SourceRange outer) {
            return !unit.before(location, outer.getBegin()) && !unit.before(outer.getEnd(), location);
        };
        in_scope &= !inside(statement_range) || inside(expr_range);
    });
    if(!in_scope) {
        return;
    }

    auto focus = unit.focus_file();
    auto content = focus.content();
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
    auto text = content.substr(range->begin, range->length());
    auto line = std::format("{} = {};", declared->head, text);

    auto single = [&](llvm::ArrayRef<const clang::Expr*> replaced,
                      const clang::Stmt* first) -> std::optional<std::vector<TextReplacement>> {
        auto insertion = placed_before(unit, hoisting->block, first, line);
        if(!insertion) {
            return std::nullopt;
        }
        std::vector<TextReplacement> edits;
        if(declared->moves && !declares_std_move(unit, at)) {
            auto include = include_insertion(unit);
            edits.push_back({
                .range = {include.offset, include.offset},
                .text = include.text("<utility>")
            });
        }
        edits.push_back(std::move(*insertion));
        auto use = declared->moves ? std::format("std::move({})", name) : name;
        for(const auto* occurrence: replaced) {
            auto written = replaceable_range(unit, occurrence, hoisting->block);
            edits.push_back({*written, separated(content, *written, use)});
        }
        return edits;
    };

    if(auto edits = single(llvm::ArrayRef(expr), hoisting->statement)) {
        out.push_back(CodeAction{
            .title = std::format("Extract into variable '{}'", name),
            .kind = action_kind::extract_variable,
            .edits = std::move(*edits),
        });
    }

    // Every occurrence takes the value the first computes when nothing it
    // reads changes in between; an lvalue's names then designate one object.
    if(effects(unit.context(), expr) != Effects::None ||
       (!expr->isLValue() && expr->getType()->getAsCXXRecordDecl())) {
        return;
    }
    auto locals = local_reads(expr,
                              options.CPlusPlus && expr->isLValue() && !expr->refersToBitField());
    auto found = locals ? occurrences(unit, hoisting->block, expr) : std::nullopt;
    if(!found || found->size() < 2) {
        return;
    }
    auto first = body.hoisting(unit.context(), found->front());
    if(!first || first->block != hoisting->block) {
        return;
    }
    if(!options.CPlusPlus && ranges::any_of(*found, [&](const clang::Expr* occurrence) {
           auto* cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(body.parent(occurrence));
           return !cast || cast->getCastKind() != clang::CK_LValueToRValue;
       })) {
        return;
    }
    auto statement_of = [&](const clang::Expr* occurrence) {
        const clang::Stmt* node = occurrence;
        while(body.parent(node) != hoisting->block) {
            node = body.parent(node);
        }
        return node;
    };
    std::vector<const clang::Stmt*> region;
    bool inside = false;
    auto last = statement_of(found->back());
    for(const auto* child: hoisting->block->body()) {
        inside |= child == first->statement;
        if(inside) {
            region.push_back(child);
        }
        if(child == last) {
            break;
        }
    }
    if(!body.unchanged(*locals, region) || !reached(body, hoisting->block, first->statement)) {
        return;
    }
    if(auto edits = single(*found, first->statement)) {
        out.push_back(CodeAction{
            .title = std::format("Extract {} occurrences into variable '{}'", found->size(), name),
            .kind = action_kind::extract_variable,
            .edits = std::move(*edits),
        });
    }
}

}  // namespace clice::feature::action
