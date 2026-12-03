module clice;

import :compile.compilation;
import :feature.code_actions.action;
import :feature.code_actions.body;
import :support.text;

namespace clice::feature::action {

namespace {

/// Every name of `var` under a block, those in a type (`decltype(x)`) and
/// in a lambda included.
struct Names : clang::RecursiveASTVisitor<Names> {
    explicit Names(const clang::VarDecl* var) : var(var) {}

    bool VisitDeclRefExpr(clang::DeclRefExpr* name) {
        if(name->getDecl() == var) {
            found.push_back(name);
        }
        return true;
    }

    const clang::VarDecl* var;
    std::vector<const clang::DeclRefExpr*> found;
};

/// The written initializer `var` takes its value from: `= value` of the
/// variable's own type, past the conversions and copies clang adds.
const clang::Expr* written_value(clang::ASTContext& context, const clang::VarDecl* var) {
    if(var->getInitStyle() != clang::VarDecl::CInit) {
        return nullptr;
    }
    const auto* value = var->getInit()->IgnoreImplicit();
    while(auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(value)) {
        if(llvm::isa<clang::CXXTemporaryObjectExpr>(construct)) {
            break;
        }
        if(!construct->isElidable() || construct->getNumArgs() != 1) {
            return nullptr;
        }
        value = construct->getArg(0)->IgnoreImplicit();
    }
    if(llvm::isa<clang::InitListExpr, clang::ParenListExpr, clang::CXXParenListInitExpr>(value) ||
       !context.hasSameUnqualifiedType(value->getType(), var->getType().getNonReferenceType())) {
        return nullptr;
    }
    return value;
}

/// Whether `value` reads as one operand wherever it is put: a primary or
/// postfix expression.
bool self_contained(const clang::Expr* value) {
    if(auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(value)) {
        auto kind = call->getOperator();
        return kind == clang::OO_Call || kind == clang::OO_Subscript || kind == clang::OO_Arrow;
    }
    return llvm::isa<clang::DeclRefExpr,
                     clang::IntegerLiteral,
                     clang::FloatingLiteral,
                     clang::CharacterLiteral,
                     clang::StringLiteral,
                     clang::CXXBoolLiteralExpr,
                     clang::CXXNullPtrLiteralExpr,
                     clang::CallExpr,
                     clang::MemberExpr,
                     clang::ArraySubscriptExpr,
                     clang::ParenExpr,
                     clang::CXXThisExpr,
                     clang::CXXNamedCastExpr,
                     clang::CXXFunctionalCastExpr,
                     clang::CXXTemporaryObjectExpr,
                     clang::CXXScalarValueInitExpr,
                     clang::PredefinedExpr>(value);
}

/// Whether a name at `use` takes any expression but a comma one as it
/// is: a whole argument, initializer or returned value.
bool takes_whole(const Body& body, const clang::Expr* use) {
    const clang::Stmt* node = use;
    while(auto* parent = body.parent(node)) {
        auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(parent);
        bool converts = construct && !llvm::isa<clang::CXXTemporaryObjectExpr>(construct) &&
                        construct->getParenOrBraceRange().isInvalid();
        if(!converts &&
           !llvm::isa<clang::ImplicitCastExpr, clang::FullExpr, clang::MaterializeTemporaryExpr>(
               parent)) {
            if(auto* call = llvm::dyn_cast<clang::CallExpr>(parent)) {
                return node != call->getCallee() && !llvm::isa<clang::CXXOperatorCallExpr>(call);
            }
            return llvm::isa<clang::CXXConstructExpr,
                             clang::InitListExpr,
                             clang::ReturnStmt,
                             clang::DeclStmt,
                             clang::ParenExpr,
                             clang::CompoundStmt>(parent);
        }
        node = parent;
    }
    return false;
}

}  // namespace

void inline_variable(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto& context = unit.context();
    if(unit.lang_options().ObjC) {
        return;
    }
    const auto* var = ctx.node.get<clang::VarDecl>();
    if(!var) {
        const auto* name = ctx.node.get<clang::DeclRefExpr>();
        var = name ? llvm::dyn_cast<clang::VarDecl>(name->getDecl()) : nullptr;
    }
    if(!var || !var->isLocalVarDecl() || var->getStorageDuration() != clang::SD_Automatic ||
       var->isInvalidDecl() || !var->getInit() || var->getInit()->containsErrors() ||
       var->getInit()->isInstantiationDependent()) {
        return;
    }
    const auto* value = written_value(context, var);
    const auto* function = outermost_function(var->getLexicalDeclContext());
    bool reference = var->getType()->isReferenceType();
    // A reference stands for what an lvalue designates.
    if(!value || !function || !function->getBody() || (reference && !value->isLValue())) {
        return;
    }
    bool recursive = false;
    Body::for_each_expr(value, [&](const clang::Expr* node) {
        auto* name = llvm::dyn_cast<clang::DeclRefExpr>(node);
        recursive |= name && name->getDecl() == var;
    });
    Body body(function->getBody());
    auto* declaration = llvm::dyn_cast_or_null<clang::DeclStmt>(body.parent(var->getInit()));
    auto* block = declaration
                      ? llvm::dyn_cast_or_null<clang::CompoundStmt>(body.parent(declaration))
                      : nullptr;
    if(recursive || !block || !declaration->isSingleDecl()) {
        return;
    }

    Names names(var);
    names.TraverseStmt(const_cast<clang::CompoundStmt*>(block));
    if(names.found.empty()) {
        return;
    }
    // Each name lies in the block's own code, a lambda's captures aside,
    // and a copy is only read: what is written through a reference is
    // written through the value as well.
    for(const auto* use: names.found) {
        for(const auto* node = body.parent(use); node != block; node = body.parent(node)) {
            if(!node || llvm::isa<clang::LambdaExpr>(node)) {
                return;
            }
        }
        if(!replaceable_range(unit, body, use) || (!reference && body.written(use))) {
            return;
        }
    }
    // A value computed by itself reads the same wherever it is computed,
    // as long as what it reads keeps its value; anything else is computed
    // once, at the one name in the next statement.
    auto statements = block->body();
    auto at = ranges::find(statements, declaration);
    if(value->HasSideEffects(context)) {
        auto hoisting = body.hoisting(names.found.front());
        if(names.found.size() != 1 || !hoisting || hoisting->block != block ||
           std::next(at) == statements.end() || hoisting->statement != *std::next(at)) {
            return;
        }
    } else if(!body.unchanged(value,
                              body.statements(block, declaration, names.found.back()),
                              llvm::ArrayRef(value))) {
        return;
    }

    auto focus = unit.focus_file();
    auto content = focus.content();
    auto removed = editable_range(unit, declaration->getSourceRange());
    auto written = replaceable_range(unit, body, value);
    if(!removed || !written) {
        return;
    }
    auto text = content.substr(written->begin, written->length());
    std::uint32_t depth = 0;
    bool open_comma = false;
    for(const auto& token: focus.lexical().code_from(written->begin)) {
        if(token.range.begin >= written->end) {
            break;
        }
        if(token.kind == clang::tok::l_paren) {
            depth += 1;
        } else if(token.kind == clang::tok::r_paren) {
            depth -= 1;
        }
        open_comma |= token.kind == clang::tok::comma && depth == 0;
    }

    std::vector<TextReplacement> edits;
    auto line = line_begin(content, removed->begin);
    auto after = line_end(content, removed->end);
    if(begins_line(content, removed->begin) && content.slice(removed->end, after).trim().empty()) {
        edits.push_back({
            {line, after},
            ""
        });
    } else {
        auto end = removed->end;
        while(end < content.size() && content[end] == ' ') {
            end += 1;
        }
        edits.push_back({
            {removed->begin, end},
            ""
        });
    }
    auto comma = llvm::isa<clang::BinaryOperator>(value) &&
                 llvm::cast<clang::BinaryOperator>(value)->getOpcode() == clang::BO_Comma;
    for(const auto* use: names.found) {
        auto range = *replaceable_range(unit, body, use);
        // A macro's argument ends at a comma outside parentheses.
        bool bare = !(open_comma && use->getBeginLoc().isMacroID()) &&
                    (self_contained(value) || (!comma && takes_whole(body, use)));
        edits.push_back(
            {range, separated(content, range, bare ? text.str() : std::format("({})", text))});
    }
    out.push_back(CodeAction{
        .title = std::format("Inline variable '{}'", var->getName()),
        .kind = action_kind::inline_variable,
        .edits = std::move(edits),
    });
}

}  // namespace clice::feature::action
