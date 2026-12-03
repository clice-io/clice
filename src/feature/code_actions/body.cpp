module clice;

import :compile.compilation;
import :feature.code_actions.body;

namespace clice::feature::action {

Body::Body(const clang::Stmt* body) : body(body) {
    llvm::SmallVector<const clang::Stmt*, 32> pending{body};
    while(!pending.empty()) {
        const auto* stmt = pending.pop_back_val();
        for(const auto* child: stmt->children()) {
            if(child) {
                parents[child] = stmt;
                pending.push_back(child);
            }
        }
    }
}

const clang::Stmt* Body::outer_implicit(const clang::Stmt* stmt) const {
    while(auto* holder = parent(stmt)) {
        if(!llvm::isa<clang::ImplicitCastExpr,
                      clang::FullExpr,
                      clang::MaterializeTemporaryExpr,
                      clang::CXXBindTemporaryExpr>(holder)) {
            break;
        }
        stmt = holder;
    }
    return stmt;
}

std::optional<Hoisting> Body::hoisting(const clang::Expr* expr) const {
    const clang::Stmt* node = expr;
    for(const auto* holder = parent(node); holder; node = holder, holder = parent(holder)) {
        if(auto* block = llvm::dyn_cast<clang::CompoundStmt>(holder)) {
            return Hoisting{block, node};
        }
        if(auto* op = llvm::dyn_cast<clang::BinaryOperator>(holder);
           op && op->isLogicalOp() && node == op->getRHS()) {
            return std::nullopt;
        }
        if(auto* conditional = llvm::dyn_cast<clang::AbstractConditionalOperator>(holder);
           conditional && node != conditional->getCond()) {
            return std::nullopt;
        }
        if(auto* branch = llvm::dyn_cast<clang::IfStmt>(holder);
           branch && (node == branch->getThen() || node == branch->getElse())) {
            return std::nullopt;
        }
        if(auto* branch = llvm::dyn_cast<clang::SwitchStmt>(holder);
           branch && node == branch->getBody()) {
            return std::nullopt;
        }
        if(auto* loop = llvm::dyn_cast<clang::ForStmt>(holder); loop && node != loop->getInit()) {
            return std::nullopt;
        }
        if(auto* loop = llvm::dyn_cast<clang::CXXForRangeStmt>(holder);
           loop && node != loop->getRangeInit()) {
            return std::nullopt;
        }
        if(llvm::isa<clang::WhileStmt, clang::DoStmt, clang::LambdaExpr>(holder)) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

bool Body::written(const clang::DeclRefExpr* name) const {
    // A reference to non-const bound to it, as an argument or a variable.
    auto binds = [](clang::QualType type) {
        return type->isReferenceType() && !type.getNonReferenceType().isConstQualified();
    };
    const clang::Stmt* node = name;
    while(const auto* holder = parent(node)) {
        if(auto* cast = llvm::dyn_cast<clang::ImplicitCastExpr>(holder)) {
            auto kind = cast->getCastKind();
            if(kind == clang::CK_ArrayToPointerDecay) {
                // Indexing an array reaches an element of it.
                auto* subscript = llvm::dyn_cast_or_null<clang::ArraySubscriptExpr>(parent(cast));
                if(!subscript || subscript->getBase() != cast) {
                    return true;
                }
                node = subscript;
                continue;
            }
            if(kind != clang::CK_NoOp && kind != clang::CK_DerivedToBase &&
               kind != clang::CK_UncheckedDerivedToBase) {
                return false;
            }
            node = cast;
            continue;
        }
        if(llvm::isa<clang::ParenExpr>(holder)) {
            node = holder;
            continue;
        }
        if(auto* member = llvm::dyn_cast<clang::MemberExpr>(holder)) {
            if(member->isArrow()) {
                return false;
            }
            if(auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(member->getMemberDecl())) {
                return !method->isConst() && !method->isStatic();
            }
            node = member;
            continue;
        }
        if(auto* op = llvm::dyn_cast<clang::UnaryOperator>(holder)) {
            return op->isIncrementDecrementOp() || op->getOpcode() == clang::UO_AddrOf;
        }
        if(auto* op = llvm::dyn_cast<clang::BinaryOperator>(holder)) {
            return op->isAssignmentOp() && op->getLHS() == node;
        }
        if(llvm::isa<clang::LambdaExpr>(holder)) {
            return true;
        }
        if(auto* call = llvm::dyn_cast<clang::CallExpr>(holder)) {
            auto arguments = llvm::ArrayRef(call->getArgs(), call->getNumArgs());
            auto index = static_cast<unsigned>(ranges::find(arguments, node) - arguments.begin());
            auto* callee = call->getDirectCallee();
            if(index == arguments.size() || !callee) {
                return true;
            }
            if(auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(callee);
               method && llvm::isa<clang::CXXOperatorCallExpr>(call)) {
                if(index == 0) {
                    return !method->isConst();
                }
                index -= 1;
            }
            return index < callee->getNumParams() && binds(callee->getParamDecl(index)->getType());
        }
        if(auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(holder)) {
            auto arguments = construct->arguments();
            auto index = static_cast<unsigned>(ranges::find(arguments, node) - arguments.begin());
            auto* ctor = construct->getConstructor();
            return index < ctor->getNumParams() && binds(ctor->getParamDecl(index)->getType());
        }
        if(auto* declaration = llvm::dyn_cast<clang::DeclStmt>(holder)) {
            return ranges::any_of(declaration->decls(), [&](const clang::Decl* decl) {
                auto* var = llvm::dyn_cast<clang::VarDecl>(decl);
                return var && var->getInit() == node && binds(var->getType());
            });
        }
        return false;
    }
    return false;
}

llvm::ArrayRef<const clang::Stmt*> Body::statements(const clang::CompoundStmt* block,
                                                    const clang::Stmt* first,
                                                    const clang::Stmt* last) const {
    auto holding = [&](const clang::Stmt* node) {
        while(parent(node) != block) {
            node = parent(node);
        }
        return ranges::find(block->body_begin(), block->body_end(), node);
    };
    return llvm::ArrayRef<const clang::Stmt*>(holding(first), std::next(holding(last)));
}

bool Body::unchanged(const clang::Expr* expr,
                     llvm::ArrayRef<const clang::Stmt*> region,
                     llvm::ArrayRef<const clang::Expr*> skipped) const {
    llvm::SmallPtrSet<const clang::Decl*, 4> named;
    for_each_expr(expr, [&](const clang::Expr* node) {
        if(auto* name = llvm::dyn_cast<clang::DeclRefExpr>(node)) {
            named.insert(name->getDecl());
        }
    });
    bool kept = true;
    auto check = [&](this auto& self, const clang::Stmt* stmt) -> void {
        if(ranges::contains(skipped, stmt)) {
            return;
        }
        if(auto* name = llvm::dyn_cast<clang::DeclRefExpr>(stmt)) {
            kept &= !named.contains(name->getDecl()) || !written(name);
        }
        for(const auto* child: stmt->children()) {
            if(child) {
                self(child);
            }
        }
    };
    for(const auto* statement: region) {
        check(statement);
    }
    return kept;
}

void Body::for_each_expr(const clang::Stmt* stmt,
                         llvm::function_ref<void(const clang::Expr*)> visit) {
    llvm::SmallVector<const clang::Stmt*, 32> pending{stmt};
    while(!pending.empty()) {
        const auto* next = pending.pop_back_val();
        if(auto* expr = llvm::dyn_cast<clang::Expr>(next)) {
            visit(expr);
        }
        auto first = pending.size();
        for(const auto* child: next->children()) {
            if(child) {
                pending.push_back(child);
            }
        }
        ranges::reverse(pending.begin() + static_cast<std::ptrdiff_t>(first), pending.end());
    }
}

const clang::FunctionDecl* outermost_function(const clang::DeclContext* context) {
    const clang::FunctionDecl* function = nullptr;
    for(; context; context = context->getLexicalParent()) {
        if(auto* found = llvm::dyn_cast<clang::FunctionDecl>(context)) {
            function = found;
            continue;
        }
        auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(context);
        if(!record || !record->isLambda()) {
            break;
        }
    }
    return function;
}

std::optional<LocalSourceRange> replaceable_range(CompilationUnit& unit,
                                                  const Body& body,
                                                  const clang::Expr* expr) {
    auto focus = unit.focus_file();
    auto source = expr->getSourceRange();
    auto written = focus.written_range(source);
    if(!written || (source.getBegin().isFileID() && source.getEnd().isFileID())) {
        return written;
    }
    auto& tokens = focus.tokens();
    auto spelled = tokens.spelled();
    auto first = tokens.spelled_at_or_after(written->begin);
    auto last = tokens.spelled_at_or_after(written->end);
    auto expansions = tokens.expansions_overlapping(spelled.slice(first, last - first));
    if(expansions.size() != 1) {
        return std::nullopt;
    }
    const auto& expansion = expansions.front();
    LocalSourceRange invocation{expansion.spelled.front().range.begin,
                                expansion.spelled.back().range.end};
    if(*written == invocation) {
        return written;
    }
    if(written->begin <= invocation.begin || written->end >= invocation.end ||
       ranges::any_of(expansion.expanded, [&](const clang::syntax::Token& token) {
           return unit.concatenated(token.location());
       })) {
        return std::nullopt;
    }
    // Another expansion of the argument is another expression written
    // there; the casts around this one share its location.
    auto begin = expr->getBeginLoc();
    auto at = unit.written_location(begin);
    bool again = false;
    Body::for_each_expr(body.root(), [&](const clang::Expr* other) {
        again |= other->getBeginLoc() != begin && other->getBeginLoc().isMacroID() &&
                 unit.written_location(other->getBeginLoc()) == at;
    });
    if(again) {
        return std::nullopt;
    }
    return written;
}

std::string fresh_name(CompilationUnit& unit,
                       llvm::StringRef base,
                       LocalSourceRange within,
                       llvm::function_ref<bool(llvm::StringRef)> taken) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    llvm::StringSet<> spelled;
    for(const auto& token: focus.lexical().code_from(within.begin)) {
        if(token.range.begin >= within.end) {
            break;
        }
        if(token.is_identifier()) {
            spelled.insert(token.text(content));
        }
    }
    auto& identifiers = unit.context().Idents;
    std::string name = base.str();
    for(std::uint32_t suffix = 2;
        spelled.contains(name) || identifiers.get(name).hadMacroDefinition() ||
        (taken && taken(name));
        suffix += 1) {
        name = std::format("{}{}", base, suffix);
    }
    return name;
}

std::string separated(llvm::StringRef content, LocalSourceRange range, std::string text) {
    auto identifier = [](char c) {
        return clang::isAsciiIdentifierContinue(c);
    };
    if(!text.empty() && range.begin > 0 && identifier(content[range.begin - 1]) &&
       identifier(text.front())) {
        text.insert(text.begin(), ' ');
    }
    if(!text.empty() && range.end < content.size() && identifier(content[range.end]) &&
       identifier(text.back())) {
        text += ' ';
    }
    return text;
}

}  // namespace clice::feature::action
