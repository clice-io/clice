module clice;

import :compile.compilation;
import :compile.directive;
import :feature.code_actions.action;
import :feature.code_actions.body;
import :support.text;
import :syntax.lexical_scan;

namespace clice::feature::action {

namespace {

/// What a selection takes out of its function: an expression, whose value
/// the new function returns, or statements of one block.
struct Selected {
    const clang::Expr* expr = nullptr;

    const clang::CompoundStmt* block = nullptr;

    const clang::Stmt* first = nullptr;

    const clang::Stmt* last = nullptr;

    /// The text the call replaces: the expression, or the statements
    /// through the `;` ending the last.
    LocalSourceRange range;

    /// Where the code is in the translation unit, for what lies within.
    clang::SourceRange source;
};

bool overlaps(LocalSourceRange a, LocalSourceRange b) {
    return a.begin < b.end && b.begin < a.end;
}

/// Whether `stmt` ends with a `;` its range leaves out: an expression, a
/// jump, a `do` loop, or a statement ending in one of them.
bool leaves_out_semi(const clang::Stmt* stmt) {
    while(true) {
        if(auto* branch = llvm::dyn_cast<clang::IfStmt>(stmt)) {
            stmt = branch->getElse() ? branch->getElse() : branch->getThen();
        } else if(auto* loop = llvm::dyn_cast<clang::WhileStmt>(stmt)) {
            stmt = loop->getBody();
        } else if(auto* loop = llvm::dyn_cast<clang::ForStmt>(stmt)) {
            stmt = loop->getBody();
        } else if(auto* loop = llvm::dyn_cast<clang::CXXForRangeStmt>(stmt)) {
            stmt = loop->getBody();
        } else if(auto* branch = llvm::dyn_cast<clang::SwitchStmt>(stmt)) {
            stmt = branch->getBody();
        } else if(auto* label = llvm::dyn_cast<clang::LabelStmt>(stmt)) {
            stmt = label->getSubStmt();
        } else if(auto* label = llvm::dyn_cast<clang::SwitchCase>(stmt)) {
            stmt = label->getSubStmt();
        } else if(auto* attributed = llvm::dyn_cast<clang::AttributedStmt>(stmt)) {
            stmt = attributed->getSubStmt();
        } else {
            return llvm::isa<clang::Expr,
                             clang::ReturnStmt,
                             clang::CoreturnStmt,
                             clang::BreakStmt,
                             clang::ContinueStmt,
                             clang::GotoStmt,
                             clang::IndirectGotoStmt,
                             clang::DoStmt>(stmt);
        }
    }
}

/// The text of a statement of a block: what the macros writing it span,
/// through the `;` ending it when its range stops short of that.
std::optional<LocalSourceRange> statement_text(CompilationUnit& unit, const clang::Stmt* stmt) {
    auto focus = unit.focus_file();
    auto range = focus.produced_range(stmt->getSourceRange());
    if(!range) {
        return std::nullopt;
    }
    auto& tokens = focus.tokens();
    auto spelled = tokens.spelled();
    auto next = tokens.spelled_at_or_after(range->end);
    auto last = code_before(spelled, next);
    auto after = next < spelled.size() && spelled[next].kind == clang::tok::comment
                     ? code_after(spelled, next)
                     : std::optional<std::size_t>(next);
    if(last && spelled[*last].kind != clang::tok::semi && leaves_out_semi(stmt) && after &&
       *after < spelled.size() && spelled[*after].kind == clang::tok::semi) {
        range->end = spelled[*after].range.end;
    }
    return range;
}

/// The text of a statement without the `;` ending it, which a selection
/// may leave out.
std::optional<LocalSourceRange> statement_core(CompilationUnit& unit, const clang::Stmt* stmt) {
    auto range = unit.focus_file().produced_range(stmt->getSourceRange());
    if(range && range->length() > 1 && unit.focus_file().content()[range->end - 1] == ';') {
        range->end -= 1;
    }
    return range;
}

/// Whether each conditional directive in `range` of the focus file has
/// its `#if` and its `#endif` there: moved, they keep the code they hold.
bool whole_conditionals(CompilationUnit& unit, LocalSourceRange range) {
    auto focus = unit.focus_file();
    std::uint32_t depth = 0;
    for(const auto& condition: unit.directives()[focus.file()].conditions) {
        auto at = unit.produced_at(condition.loc);
        if(at.file != focus.file() || !range.contains(at.offset)) {
            continue;
        }
        switch(condition.kind) {
            case Condition::If:
            case Condition::Ifdef:
            case Condition::Ifndef: depth += 1; break;
            case Condition::EndIf:
                if(depth == 0) {
                    return false;
                }
                depth -= 1;
                break;
            default:
                if(depth == 0) {
                    return false;
                }
                break;
        }
    }
    return depth == 0;
}

/// Statements `first` through `last` of `block`, when no macro writing
/// them writes a statement around them too, nor does a conditional
/// directive begin or end among them alone.
std::optional<Selected> statements(CompilationUnit& unit,
                                   const clang::CompoundStmt* block,
                                   const clang::Stmt* first,
                                   const clang::Stmt* last) {
    auto begin = statement_text(unit, first);
    auto end = statement_text(unit, last);
    if(!begin || !end) {
        return std::nullopt;
    }
    LocalSourceRange range{begin->begin, end->end};
    if(!whole_conditionals(unit, range)) {
        return std::nullopt;
    }
    auto body = block->body();
    auto at = ranges::find(body, first);
    auto after = ranges::find(body, last) + 1;
    if(at != body.begin()) {
        auto previous = statement_text(unit, *(at - 1));
        if(!previous || previous->end > range.begin) {
            return std::nullopt;
        }
    }
    if(after != body.end()) {
        auto next = statement_text(unit, *after);
        if(!next || next->begin < range.end) {
            return std::nullopt;
        }
    }
    return Selected{
        .block = block,
        .first = first,
        .last = last,
        .range = range,
        .source = {first->getBeginLoc(), last->getEndLoc()},
    };
}

/// What the selection covers: whole statements of one block, or one
/// expression evaluated where it stands.
std::optional<Selected> select(const Context& ctx, const Body& body) {
    auto& unit = ctx.unit;
    auto selection = ctx.selection;
    if(const auto* block = ctx.node.get<clang::CompoundStmt>()) {
        auto brace = editable_range(unit, block->getLBracLoc());
        if(!brace) {
            return std::nullopt;
        }
        if(!selection.contains(*brace)) {
            const clang::Stmt* first = nullptr;
            const clang::Stmt* last = nullptr;
            const clang::Stmt* previous = nullptr;
            for(const auto* child: block->body()) {
                auto text = statement_text(unit, child);
                auto core = statement_core(unit, child);
                if(!text || !core) {
                    return std::nullopt;
                }
                if(selection.contains(*core)) {
                    if(last && last != previous) {
                        return std::nullopt;
                    }
                    first = first ? first : child;
                    last = child;
                } else if(overlaps(*text, selection)) {
                    return std::nullopt;
                }
                previous = child;
            }
            if(!first) {
                return std::nullopt;
            }
            return statements(unit, block, first, last);
        }
    }
    // A declaration selected whole is its declaration statement.
    const auto* stmt = ctx.node.get<clang::Stmt>();
    if(!stmt && ctx.node.get<clang::VarDecl>() && ctx.node.parent) {
        stmt = ctx.node.parent->get<clang::DeclStmt>();
    }
    if(!stmt) {
        return std::nullopt;
    }
    auto* holder =
        llvm::dyn_cast_or_null<clang::CompoundStmt>(body.parent(body.outer_implicit(stmt)));
    if(holder) {
        auto core = statement_core(unit, stmt);
        if(!core || !selection.contains(*core)) {
            return std::nullopt;
        }
        return statements(unit, holder, body.outer_implicit(stmt), body.outer_implicit(stmt));
    }
    const auto* expr = llvm::dyn_cast<clang::Expr>(stmt);
    // A name stays as written; an array initializes an element only as the
    // literal it is written.
    if(!expr || llvm::isa<clang::DeclRefExpr>(expr->IgnoreParens()) || expr->hasPlaceholderType() ||
       !body.evaluated(expr) || body.constant_needed(unit.context(), expr) ||
       (expr->getType()->isArrayType() &&
        llvm::isa_and_present<clang::InitListExpr, clang::CXXParenListInitExpr>(
            body.parent(expr)))) {
        return std::nullopt;
    }
    auto range = replaceable_range(unit, body, expr);
    if(!range || !selection.contains(*range)) {
        return std::nullopt;
    }
    return Selected{.expr = expr, .range = *range, .source = expr->getSourceRange()};
}

/// A variable of the enclosing functions the code reads or changes.
struct Captured {
    const clang::ValueDecl* decl;
    /// The strongest use the code makes of it.
    Use use = Use::Read;
};

/// What the selected code refers to and how it leaves.
struct Survey : clang::RecursiveASTVisitor<Survey> {
    using Base = clang::RecursiveASTVisitor<Survey>;

    Survey(CompilationUnit& unit, const Body& body, clang::SourceRange source) :
        unit(unit), body(body), source(source) {}

    bool within(clang::SourceLocation location) const {
        return !unit.before(location, source.getBegin()) && !unit.before(source.getEnd(), location);
    }

    bool inside(const clang::Decl* decl) const {
        return within(decl->getLocation());
    }

    bool TraverseLambdaExpr(clang::LambdaExpr* lambda) {
        for(const auto& capture: lambda->captures()) {
            if(capture.capturesThis()) {
                uses_this = true;
            } else if(capture.capturesVariable() && capture.getCaptureKind() == clang::LCK_ByRef &&
                      nested == 0 && !inside(capture.getCapturedVar())) {
                capture_variable(capture.getCapturedVar(), Use::Address);
            }
        }
        lambdas += 1;
        auto result = Base::TraverseLambdaExpr(lambda);
        lambdas -= 1;
        return result;
    }

    /// The members of a local class run apart from the code around them.
    bool TraverseDecl(clang::Decl* decl) {
        if(!llvm::isa_and_present<clang::FunctionDecl>(decl)) {
            return Base::TraverseDecl(decl);
        }
        nested += 1;
        auto result = Base::TraverseDecl(decl);
        nested -= 1;
        return result;
    }

    bool TraverseForStmt(clang::ForStmt* loop) {
        return in_loop([&] { return Base::TraverseForStmt(loop); });
    }

    bool TraverseWhileStmt(clang::WhileStmt* loop) {
        return in_loop([&] { return Base::TraverseWhileStmt(loop); });
    }

    bool TraverseDoStmt(clang::DoStmt* loop) {
        return in_loop([&] { return Base::TraverseDoStmt(loop); });
    }

    bool TraverseCXXForRangeStmt(clang::CXXForRangeStmt* loop) {
        return in_loop([&] { return Base::TraverseCXXForRangeStmt(loop); });
    }

    /// `decltype(x)` is the type `x` is declared with: so must its
    /// parameter be.
    bool TraverseDecltypeTypeLoc(clang::DecltypeTypeLoc loc, bool traverse_qualifier = true) {
        typed += 1;
        auto result = Base::TraverseDecltypeTypeLoc(loc, traverse_qualifier);
        typed -= 1;
        return result;
    }

    bool TraverseSwitchStmt(clang::SwitchStmt* selection) {
        switches += 1;
        auto result = Base::TraverseSwitchStmt(selection);
        switches -= 1;
        return result;
    }

    bool VisitExpr(clang::Expr* expr) {
        broken |= expr->containsErrors();
        return true;
    }

    bool VisitCXXThisExpr(clang::CXXThisExpr*) {
        uses_this |= nested == 0;
        return true;
    }

    bool VisitDeclRefExpr(clang::DeclRefExpr* name) {
        if(nested == 0) {
            refer(name->getDecl(), name);
            if(auto* found = name->getFoundDecl(); found != name->getDecl()) {
                refer(found, nullptr);
            }
        }
        return true;
    }

    /// A member reached through an object is found in the object's class
    /// anywhere; only its access depends on where the code is.
    bool VisitMemberExpr(clang::MemberExpr* member) {
        if(nested == 0) {
            note_access(member->getMemberDecl());
        }
        return true;
    }

    bool VisitCXXConstructExpr(clang::CXXConstructExpr* construct) {
        if(nested == 0) {
            note_access(construct->getConstructor());
        }
        return true;
    }

    bool VisitTagTypeLoc(clang::TagTypeLoc loc) {
        refer_type(loc.getDecl());
        return true;
    }

    bool VisitTypedefTypeLoc(clang::TypedefTypeLoc loc) {
        refer_type(loc.getDecl());
        return true;
    }

    bool VisitUsingTypeLoc(clang::UsingTypeLoc loc) {
        refer_type(loc.getDecl());
        return true;
    }

    bool VisitTemplateTypeParmTypeLoc(clang::TemplateTypeParmTypeLoc loc) {
        refer_type(loc.getDecl());
        return true;
    }

    bool VisitTemplateSpecializationTypeLoc(clang::TemplateSpecializationTypeLoc loc) {
        if(auto* decl = loc.getTypePtr()->getTemplateName().getAsTemplateDecl()) {
            refer_type(decl);
        }
        return true;
    }

    /// `return x;` moves from a local object `x`, not from the parameter
    /// referring to it that the new function would return.
    bool VisitReturnStmt(clang::ReturnStmt* ret) {
        if(nested > 0 || lambdas > 0) {
            return true;
        }
        returns = true;
        const auto* value = ret->getRetValue();
        while(value) {
            value = value->IgnoreImplicit()->IgnoreParens();
            auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(value);
            if(!construct || llvm::isa<clang::CXXTemporaryObjectExpr>(construct) ||
               construct->isListInitialization() || construct->getNumArgs() == 0 ||
               (construct->getNumArgs() > 1 &&
                !llvm::isa<clang::CXXDefaultArgExpr>(construct->getArg(1)))) {
                break;
            }
            value = construct->getArg(0);
        }
        auto* name = llvm::dyn_cast_or_null<clang::DeclRefExpr>(value);
        auto* var = name ? llvm::dyn_cast<clang::VarDecl>(name->getDecl()) : nullptr;
        auto type = var ? var->getType().getNonReferenceType() : clang::QualType();
        moves_local |= var && !inside(var) && var->getDeclContext()->isFunctionOrMethod() &&
                       !var->getType()->isLValueReferenceType() &&
                       (type->isRecordType() || type->isDependentType());
        return true;
    }

    bool VisitBreakStmt(clang::BreakStmt*) {
        leaves |= nested == 0 && lambdas == 0 && loops == 0 && switches == 0;
        return true;
    }

    bool VisitContinueStmt(clang::ContinueStmt*) {
        leaves |= nested == 0 && lambdas == 0 && loops == 0;
        return true;
    }

    bool VisitSwitchCase(clang::SwitchCase*) {
        leaves |= nested == 0 && lambdas == 0 && switches == 0;
        return true;
    }

    bool VisitGotoStmt(clang::GotoStmt* jump) {
        leaves |= nested == 0 && lambdas == 0 && !inside(jump->getLabel());
        return true;
    }

    bool VisitLabelStmt(clang::LabelStmt*) {
        labels = true;
        return true;
    }

    bool VisitIndirectGotoStmt(clang::IndirectGotoStmt*) {
        leaves = true;
        return true;
    }

    bool VisitAddrLabelExpr(clang::AddrLabelExpr*) {
        leaves = true;
        return true;
    }

    /// Memory `alloca` gives lives as long as the function calling it, and
    /// `va_start` reads that function's variadic arguments.
    // LIMITATION: what ties code to the function running it is refused as
    // listed here; what is not listed (`setjmp`, `[[clang::musttail]]`)
    // moves into the new function as it is.
    bool VisitCallExpr(clang::CallExpr* call) {
        auto* callee = call->getDirectCallee();
        auto* name = callee ? callee->getIdentifier() : nullptr;
        auto spelled = name ? name->getName() : llvm::StringRef();
        frame_bound |= nested == 0 && lambdas == 0 &&
                       (spelled == "alloca" || spelled == "_alloca" ||
                        spelled.starts_with("__builtin_alloca") || spelled.ends_with("va_start"));
        return true;
    }

    bool VisitCoreturnStmt(clang::CoreturnStmt*) {
        suspends |= lambdas == 0 && nested == 0;
        return true;
    }

    bool VisitCoroutineSuspendExpr(clang::CoroutineSuspendExpr*) {
        suspends |= lambdas == 0 && nested == 0;
        return true;
    }

    bool VisitDependentCoawaitExpr(clang::DependentCoawaitExpr*) {
        suspends |= lambdas == 0 && nested == 0;
        return true;
    }

    /// `__func__` and `std::source_location::current()` say where they
    /// are written; a macro's (`assert`) say where it is invoked.
    bool VisitPredefinedExpr(clang::PredefinedExpr* expr) {
        located |= lambdas == 0 && nested == 0 && expr->getLocation().isFileID();
        return true;
    }

    bool VisitSourceLocExpr(clang::SourceLocExpr* expr) {
        located |= lambdas == 0 && nested == 0 && expr->getLocation().isFileID();
        return true;
    }

    /// A default argument of `std::source_location::current()` says where
    /// the call is.
    bool VisitCXXDefaultArgExpr(clang::CXXDefaultArgExpr* argument) {
        Body::for_each_expr(argument->getExpr(), [&](const clang::Expr* node) {
            located |= lambdas == 0 && nested == 0 && llvm::isa<clang::SourceLocExpr>(node);
        });
        return true;
    }

    bool VisitCXXDefaultInitExpr(clang::CXXDefaultInitExpr* initializer) {
        Body::for_each_expr(initializer->getExpr(), [&](const clang::Expr* node) {
            located |= lambdas == 0 && nested == 0 && llvm::isa<clang::SourceLocExpr>(node);
        });
        return true;
    }

    template <typename Traverse>
    bool in_loop(Traverse traverse) {
        loops += 1;
        auto result = traverse();
        loops -= 1;
        return result;
    }

    void capture_variable(const clang::ValueDecl* decl, Use use) {
        auto found = ranges::find(captured, decl, &Captured::decl);
        if(found == captured.end()) {
            captured.push_back({decl, use});
        } else {
            found->use = std::max(found->use, use);
        }
    }

    void refer(const clang::NamedDecl* decl, const clang::DeclRefExpr* name) {
        // An enumerator is found in the scope its enumeration is in.
        const auto* context = decl->getDeclContext();
        while(llvm::isa<clang::EnumDecl>(context)) {
            context = context->getParent();
        }
        if(llvm::isa<clang::NonTypeTemplateParmDecl>(decl)) {
            needs_class = true;
            return;
        }
        if(context->isFunctionOrMethod()) {
            if(inside(decl)) {
                return;
            }
            bool variable = llvm::isa<clang::VarDecl, clang::BindingDecl>(decl);
            // A parameter is no constant, and a lambda reaches it only
            // through a capture, which a static local needs none of.
            auto* var = llvm::dyn_cast<clang::VarDecl>(decl);
            foreign |= var && lambdas > 0 && !var->hasLocalStorage();
            constant_use |= var && name && var->isUsableInConstantExpressions(unit.context()) &&
                            (typed > 0 || !body.evaluated(name));
            if(variable && name && typed > 0) {
                capture_variable(llvm::cast<clang::ValueDecl>(decl), Use::Read);
                declared_type.push_back(llvm::cast<clang::ValueDecl>(decl));
            } else if(variable && name) {
                capture_variable(llvm::cast<clang::ValueDecl>(decl), body.use(name));
            } else if(!variable) {
                foreign = true;
            }
            return;
        }
        // A class's member a name finds unqualified is found through the
        // class's scope.
        if(auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(context);
           record && !record->isLambda()) {
            needs_class |= !name || !name->hasQualifier();
            note_access(decl);
            return;
        }
        if(context->isFileContext() || context->isExternCContext() ||
           llvm::isa<clang::LinkageSpecDecl, clang::ExportDecl>(context)) {
            file_scope.push_back(decl);
        }
    }

    void note_access(const clang::NamedDecl* decl) {
        auto access = decl->getAccess();
        auto* owner = llvm::dyn_cast<clang::CXXRecordDecl>(decl->getDeclContext());
        if(owner && access != clang::AS_public && access != clang::AS_none) {
            private_member = true;
            if(!ranges::contains(private_owners, owner->getCanonicalDecl())) {
                private_owners.push_back(owner->getCanonicalDecl());
            }
        }
    }

    void refer_type(const clang::NamedDecl* decl) {
        if(nested > 0) {
            return;
        }
        if(llvm::isa<clang::TemplateTypeParmDecl, clang::TemplateTemplateParmDecl>(decl)) {
            needs_class = true;
            return;
        }
        refer(decl, nullptr);
    }

    CompilationUnit& unit;
    const Body& body;
    clang::SourceRange source;

    std::vector<Captured> captured;

    /// The captured variables a `decltype` names.
    std::vector<const clang::ValueDecl*> declared_type;

    /// The classes whose private or protected members it names.
    std::vector<const clang::CXXRecordDecl*> private_owners;

    /// The declarations at file scope it names, which must be declared
    /// where the new function goes.
    std::vector<const clang::NamedDecl*> file_scope;

    std::uint32_t lambdas = 0;
    std::uint32_t nested = 0;
    std::uint32_t loops = 0;
    std::uint32_t switches = 0;
    std::uint32_t typed = 0;

    bool uses_this = false;
    bool needs_class = false;
    bool private_member = false;
    /// A local declaration of the function other than a variable (a type,
    /// an enumerator, a using-declaration), or a static local a lambda reads.
    bool foreign = false;
    bool returns = false;
    bool moves_local = false;
    bool leaves = false;
    bool labels = false;
    bool suspends = false;
    bool located = false;
    bool frame_bound = false;
    /// A variable of the function a constant is computed from.
    bool constant_use = false;
    bool broken = false;
};

/// The declarations of the selection the code after it names.
struct Later : clang::RecursiveASTVisitor<Later> {
    Later(const Survey& survey) : survey(survey) {}

    bool VisitDeclRefExpr(clang::DeclRefExpr* name) {
        note(name->getDecl());
        note(name->getFoundDecl());
        return true;
    }

    bool VisitTagTypeLoc(clang::TagTypeLoc loc) {
        note(loc.getDecl());
        return true;
    }

    bool VisitTypedefTypeLoc(clang::TypedefTypeLoc loc) {
        note(loc.getDecl());
        return true;
    }

    bool VisitUsingTypeLoc(clang::UsingTypeLoc loc) {
        note(loc.getDecl());
        return true;
    }

    bool VisitGotoStmt(clang::GotoStmt* jump) {
        note(jump->getLabel());
        return true;
    }

    void note(const clang::NamedDecl* decl) {
        if(survey.inside(decl) && !ranges::contains(used, decl)) {
            used.push_back(decl);
        }
    }

    const Survey& survey;
    std::vector<const clang::NamedDecl*> used;
};

/// What the rest of the function does to the selection: a `goto` outside
/// it jumping to a label inside, a using-directive or a namespace alias
/// at block scope, which the names in it may be found through and the
/// new function does not see.
struct Outside : clang::RecursiveASTVisitor<Outside> {
    explicit Outside(const Survey& survey) : survey(survey) {}

    bool VisitGotoStmt(clang::GotoStmt* jump) {
        interferes |= survey.inside(jump->getLabel()) && !survey.within(jump->getGotoLoc());
        return true;
    }

    bool VisitUsingDirectiveDecl(clang::UsingDirectiveDecl* directive) {
        interferes |= !survey.inside(directive);
        return true;
    }

    bool VisitNamespaceAliasDecl(clang::NamespaceAliasDecl* alias) {
        interferes |= !survey.inside(alias);
        return true;
    }

    const Survey& survey;
    bool interferes = false;
};

/// Whether every block under `stmt` ends in a brace of its own: one the
/// file leaves open ends where the parser gave up, and moving its text
/// would close it elsewhere.
bool closed(CompilationUnit& unit, const clang::Stmt* stmt) {
    auto content = unit.focus_file().content();
    llvm::SmallVector<const clang::Stmt*, 16> pending{stmt};
    while(!pending.empty()) {
        const auto* next = pending.pop_back_val();
        if(auto* block = llvm::dyn_cast<clang::CompoundStmt>(next)) {
            auto brace = editable_range(unit, block->getRBracLoc());
            if(!brace || brace->begin >= content.size() || content[brace->begin] != '}') {
                return false;
            }
        }
        for(const auto* child: next->children()) {
            if(child) {
                pending.push_back(child);
            }
        }
    }
    return true;
}

/// Whether running `stmt` may go on to what follows it; a `return`, a
/// `throw` and a call that does not return end it, and so does a block,
/// or an `if` with an `else`, all of whose paths end.
bool falls_through(const clang::Stmt* stmt) {
    if(llvm::isa<clang::ReturnStmt>(stmt)) {
        return false;
    }
    if(auto* expr = llvm::dyn_cast<clang::Expr>(stmt)) {
        expr = expr->IgnoreParenImpCasts();
        if(auto* cleanups = llvm::dyn_cast<clang::ExprWithCleanups>(expr)) {
            expr = cleanups->getSubExpr()->IgnoreParenImpCasts();
        }
        if(llvm::isa<clang::CXXThrowExpr>(expr)) {
            return false;
        }
        auto* call = llvm::dyn_cast<clang::CallExpr>(expr);
        auto* callee = call ? call->getDirectCallee() : nullptr;
        return !callee || !callee->isNoReturn();
    }
    if(auto* block = llvm::dyn_cast<clang::CompoundStmt>(stmt)) {
        return ranges::all_of(block->body(), falls_through);
    }
    if(auto* branch = llvm::dyn_cast<clang::IfStmt>(stmt)) {
        return !branch->getElse() || falls_through(branch->getThen()) ||
               falls_through(branch->getElse());
    }
    if(auto* attributed = llvm::dyn_cast<clang::AttributedStmt>(stmt)) {
        return falls_through(attributed->getSubStmt());
    }
    if(auto* attempt = llvm::dyn_cast<clang::CXXTryStmt>(stmt)) {
        if(falls_through(attempt->getTryBlock())) {
            return true;
        }
        for(unsigned index = 0; index < attempt->getNumHandlers(); index += 1) {
            if(falls_through(attempt->getHandler(index)->getHandlerBlock())) {
                return true;
            }
        }
        return false;
    }
    return true;
}

/// `range` of the focus file with the indentation of its first line taken
/// off each line and `indent` put on instead; a line a raw string goes on
/// stays as it is.
std::string reindented(CompilationUnit& unit, LocalSourceRange range, llvm::StringRef indent) {
    auto focus = unit.focus_file();
    auto content = focus.content();
    auto original = line_indent(content, range.begin);
    const auto& raw = focus.lexical().raw_strings;
    std::string text;
    auto offset = range.begin;
    bool first = true;
    for(auto line: llvm::split(content.slice(range.begin, range.end), '\n')) {
        bool in_raw = ranges::any_of(raw, [&](LocalSourceRange string) {
            return string.begin < offset && offset < string.end;
        });
        auto next = offset + static_cast<std::uint32_t>(line.size()) + 1;
        if(!first) {
            text += '\n';
        }
        if(in_raw) {
            text += line;
        } else {
            if(!first) {
                line.consume_front(original);
            }
            if(!line.trim().empty()) {
                text += indent;
            }
            text += line;
        }
        first = false;
        offset = next;
    }
    return text;
}

/// Where the code of the function to extract into goes, and how it is
/// declared.
enum class Placement : std::uint8_t {
    /// A function at file scope right before the enclosing one.
    Free,
    /// A member defined in the class body, at its end.
    InClass,
    /// A member declared at the end of the class body and defined right
    /// before the enclosing function's out-of-line definition.
    OutOfLine,
};

/// Whether `decl` is declared before `at`, or by the compiler itself.
bool declared_before(CompilationUnit& unit, const clang::Decl* decl, clang::SourceLocation at) {
    return ranges::any_of(decl->redecls(), [&](const clang::Decl* redecl) {
        return redecl->getLocation().isInvalid() || unit.before(redecl->getLocation(), at);
    });
}

/// Whether every class, enumeration, alias and template a type names is
/// declared before `at`.
struct NamedBefore : clang::RecursiveASTVisitor<NamedBefore> {
    NamedBefore(CompilationUnit& unit, clang::SourceLocation at) : unit(unit), at(at) {}

    bool VisitTagType(clang::TagType* type) {
        return check(type->getDecl());
    }

    bool VisitTypedefType(clang::TypedefType* type) {
        return check(type->getDecl());
    }

    bool VisitUsingType(clang::UsingType* type) {
        return check(type->getDecl());
    }

    bool VisitTemplateSpecializationType(clang::TemplateSpecializationType* type) {
        auto* decl = type->getTemplateName().getAsTemplateDecl();
        return !decl || check(decl);
    }

    bool check(const clang::Decl* decl) {
        declared &= declared_before(unit, decl, at);
        return declared;
    }

    CompilationUnit& unit;
    clang::SourceLocation at;
    bool declared = true;
};

/// Whether the members of `record` may name the private and protected
/// members of `owner`: their own class's, an enclosing or a base class's,
/// or those of a class befriending `record`.
bool reaches_private(const clang::CXXRecordDecl* record, const clang::CXXRecordDecl* owner) {
    if(owner->Encloses(record) || record->isDerivedFrom(owner)) {
        return true;
    }
    return ranges::any_of(owner->friends(), [&](const clang::FriendDecl* friend_decl) {
        const auto* type = friend_decl->getFriendType();
        const auto* befriended = type ? type->getType()->getAsCXXRecordDecl() : nullptr;
        return befriended && befriended->getCanonicalDecl() == record->getCanonicalDecl();
    });
}

/// Whether a class or one of its bases declares `name`.
bool declares(const clang::CXXRecordDecl* record, clang::DeclarationName name) {
    if(!record->lookup(name).empty()) {
        return true;
    }
    const auto* definition = record->getDefinition();
    return definition &&
           ranges::any_of(definition->bases(), [&](const clang::CXXBaseSpecifier& base) {
               const auto* base_record = base.getType()->getAsCXXRecordDecl();
               return base_record && declares(base_record, name);
           });
}

}  // namespace

void extract_function(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    auto& context = unit.context();
    const auto& options = unit.lang_options();
    if(ctx.selection.length() == 0 || options.ObjC || (options.CPlusPlus && !options.CPlusPlus11)) {
        return;
    }
    const auto* inner = llvm::dyn_cast<clang::FunctionDecl>(&ctx.node.decl_context());
    const auto* outer = inner ? outermost_function(inner) : nullptr;
    if(!outer || !outer->getBody() || outer->getFriendObjectKind() != clang::Decl::FOK_None) {
        return;
    }
    // LIMITATION: code of a function template or a generic lambda is not
    // extracted: the template's own parameters would have to become the
    // new function's.
    for(const clang::DeclContext* context = inner; context; context = context->getLexicalParent()) {
        auto* function = llvm::dyn_cast<clang::FunctionDecl>(context);
        if(!function) {
            continue;
        }
        if(function->getDescribedFunctionTemplate() ||
           function->isFunctionTemplateSpecialization()) {
            return;
        }
        if(function == outer) {
            break;
        }
    }
    Body body(outer->getBody());
    auto selected = select(ctx, body);
    if(!selected) {
        return;
    }

    // The statements taken, the expression alone for one.
    std::vector<const clang::Stmt*> taken_code;
    if(selected->expr) {
        taken_code.push_back(selected->expr);
    } else {
        bool inside = false;
        for(const auto* child: selected->block->body()) {
            inside |= child == selected->first;
            if(inside) {
                taken_code.push_back(child);
            }
            if(child == selected->last) {
                break;
            }
        }
    }
    Survey survey(unit, body, selected->source);
    for(const auto* stmt: taken_code) {
        survey.TraverseStmt(const_cast<clang::Stmt*>(stmt));
    }
    if(survey.broken || survey.foreign || survey.leaves || survey.suspends || survey.located ||
       survey.moves_local || survey.constant_use || survey.frame_bound ||
       !ranges::all_of(taken_code, [&](const clang::Stmt* stmt) { return closed(unit, stmt); })) {
        return;
    }

    // What the code after the selection needs from it.
    Later later(survey);
    if(!selected->expr) {
        bool after = false;
        for(const auto* child: selected->block->body()) {
            if(after) {
                later.TraverseStmt(const_cast<clang::Stmt*>(child));
            }
            after |= child == selected->last;
        }
    }
    Outside outside(survey);
    outside.TraverseStmt(const_cast<clang::Stmt*>(body.root()));
    if(outside.interferes) {
        return;
    }

    // Every path of the statements returns, or none does; one variable
    // they declare may live on past them, holding a number.
    const clang::VarDecl* result = nullptr;
    bool all_return = false;
    // A pointer or a reference to a variable the statements declare, kept
    // past them, would outlive the variable in the new function.
    // LIMITATION: a call's reference parameter is taken to end with the
    // call: a callee keeping the reference (an observer registered by
    // reference) keeps the new function's variable, which ends first.
    auto keeps = [&](const clang::DeclRefExpr* use) {
        if(body.use(use) == Use::Address) {
            return true;
        }
        const auto* holder = body.parent(use);
        while(true) {
            auto* cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(holder);
            if(!llvm::isa_and_present<clang::ParenExpr>(holder) &&
               !(cast && cast->getCastKind() == clang::CK_NoOp)) {
                break;
            }
            holder = body.parent(holder);
        }
        return llvm::isa_and_present<clang::DeclStmt,
                                     clang::InitListExpr,
                                     clang::ReturnStmt,
                                     clang::CXXConstructExpr>(holder);
    };
    auto escapes = [&](const clang::VarDecl* var) {
        bool kept = false;
        for(const auto* stmt: taken_code) {
            Body::for_each_expr(stmt, [&](const clang::Expr* node) {
                auto* use = llvm::dyn_cast<clang::DeclRefExpr>(node);
                kept |= use && use->getDecl() == var && keeps(use);
            });
        }
        return kept;
    };
    // A variable the statements declare and nothing names later still
    // lives to the end of the block: destroyed sooner, at the end of the new
    // function, it would run its destructor, or its `cleanup` function,
    // before what follows. A
    // using-directive or a namespace alias still serves the names there.
    bool last = selected->expr || selected->last == selected->block->body_back();
    for(const auto* stmt: taken_code) {
        auto* declaration = llvm::dyn_cast<clang::DeclStmt>(stmt);
        if(!declaration || last) {
            continue;
        }
        for(const auto* decl: declaration->decls()) {
            auto* var = llvm::dyn_cast<clang::VarDecl>(decl);
            if(llvm::isa<clang::UsingDirectiveDecl, clang::NamespaceAliasDecl>(decl) ||
               (var &&
                (var->needsDestruction(context) != clang::QualType::DK_none ||
                 var->hasAttr<clang::CleanupAttr>() || escapes(var) ||
                 (var->getType()->isReferenceType() && var->getInit() &&
                  llvm::isa<clang::MaterializeTemporaryExpr>(var->getInit()->IgnoreParens()))))) {
                return;
            }
        }
    }

    if(survey.returns) {
        if(selected->expr || survey.labels || !later.used.empty()) {
            return;
        }
        all_return = !ranges::all_of(taken_code, falls_through);
        if(!all_return) {
            return;
        }
    } else if(!later.used.empty()) {
        result =
            later.used.size() == 1 ? llvm::dyn_cast<clang::VarDecl>(later.used.front()) : nullptr;
        if(!result) {
            return;
        }
        auto type = result->getType();
        auto declared = ranges::any_of(taken_code, [&](const clang::Stmt* stmt) {
            auto* declaration = llvm::dyn_cast<clang::DeclStmt>(stmt);
            return declaration && declaration->isSingleDecl() &&
                   declaration->getSingleDecl() == result;
        });
        // It has its value on every path the code takes: an initializer, or
        // a statement of the code assigning it no jump passes.
        bool assigned =
            result->hasInit() || ranges::any_of(taken_code, [&](const clang::Stmt* stmt) {
                auto* op = llvm::dyn_cast<clang::BinaryOperator>(stmt);
                auto* name = op && op->getOpcode() == clang::BO_Assign
                                 ? llvm::dyn_cast<clang::DeclRefExpr>(op->getLHS()->IgnoreParens())
                                 : nullptr;
                return name && name->getDecl() == result;
            });
        if(!declared || !assigned || survey.labels ||
           !(type->isArithmeticType() || type->isEnumeralType()) || type.isVolatileQualified() ||
           result->getStorageDuration() != clang::SD_Automatic ||
           result->isUsableInConstantExpressions(context)) {
            return;
        }
    }

    // A lambda holding a copy of `*this` calls the member on its copy.
    for(const auto* node = &ctx.node; survey.uses_this && node; node = node->parent) {
        auto* lambda = node->get<clang::LambdaExpr>();
        if(lambda && ranges::any_of(lambda->captures(), [](const clang::LambdaCapture& capture) {
               return capture.getCaptureKind() == clang::LCK_StarThis;
           })) {
            return;
        }
    }

    // Placement: a member when the code needs the class, through `this`
    // or the names of its scope.
    const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(outer);
    const auto* record = method ? method->getParent() : nullptr;
    bool needs_class = survey.needs_class || survey.uses_this || survey.private_member;
    if(needs_class && !method) {
        return;
    }
    auto placement = Placement::Free;
    if(method && (needs_class || !outer->isOutOfLine())) {
        placement = outer->isOutOfLine() ? Placement::OutOfLine : Placement::InClass;
    }
    // LIMITATION: code of a function template, or of a member of a class
    // template defined out of its class, needing nothing of the class, is
    // not extracted: the new function would have to be a template itself.
    if(placement == Placement::Free && outer->isTemplated()) {
        return;
    }
    // The new member has the access of its class, not the friendship
    // another class grants the function alone.
    if(!ranges::all_of(survey.private_owners, [&](const clang::CXXRecordDecl* owner) {
           return reaches_private(record, owner);
       })) {
        return;
    }
    bool is_static = !survey.uses_this || method->isStatic();

    auto focus = unit.focus_file();
    auto content = focus.content();
    const clang::DeclContext* scope = outer->getLexicalDeclContext();
    auto insertion = declaration_start(unit, outer);
    if(!insertion) {
        return;
    }
    // The function goes before the `export` or `extern "C"` that begins
    // the declaration; an export block would export it.
    while(true) {
        auto* exported = llvm::dyn_cast<clang::ExportDecl>(scope);
        auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(scope);
        if(exported && exported->hasBraces()) {
            return;
        }
        if(!exported && !(linkage && !linkage->hasBraces())) {
            break;
        }
        auto keyword = editable_range(unit, llvm::cast<clang::Decl>(scope)->getBeginLoc());
        if(!keyword) {
            return;
        }
        insertion = begins_line(content, keyword->begin) ? line_begin(content, keyword->begin)
                                                         : keyword->begin;
        scope = scope->getLexicalParent();
    }
    // A definition naming its namespace (`int geo::area()`) finds the
    // names declared there: so must the new function, put in it too.
    std::vector<const clang::NamespaceDecl*> opened;
    if(placement == Placement::Free) {
        const auto* home = outer->getDeclContext();
        while(llvm::isa<clang::RecordDecl>(home)) {
            home = home->getParent();
        }
        const auto* lexical = scope->getRedeclContext();
        for(home = home->getRedeclContext(); lexical->Encloses(home) && !home->Equals(lexical);
            home = home->getParent()->getRedeclContext()) {
            opened.push_back(llvm::cast<clang::NamespaceDecl>(home));
        }
    }
    auto at = written_declaration(outer)->getBeginLoc();

    // The name: one nothing in the file spells, and nothing in the scopes
    // it is declared in declares.
    auto taken = [&](llvm::StringRef candidate) {
        clang::DeclarationName name(&context.Idents.get(candidate));
        if(placement != Placement::Free && declares(record, name)) {
            return true;
        }
        for(const auto* enclosing = outer->getDeclContext(); enclosing;
            enclosing = enclosing->getParent()) {
            if(!enclosing->isTransparentContext() && !enclosing->isFunctionOrMethod() &&
               !enclosing->lookup(name).empty()) {
                return true;
            }
        }
        return false;
    };
    auto name =
        fresh_name(unit, "extracted", {0, static_cast<std::uint32_t>(content.size())}, taken);

    // What the code names at file scope must be declared before it.
    if(placement != Placement::InClass &&
       !ranges::all_of(survey.file_scope,
                       [&](const clang::Decl* decl) { return declared_before(unit, decl, at); })) {
        return;
    }

    // A reference returned designates the caller's own objects: the
    // variables it names as lvalues are passed by reference.
    clang::QualType returned = context.VoidTy;
    bool auto_return = false;
    llvm::SmallVector<const clang::ValueDecl*, 2> referenced;
    if(selected->expr) {
        const auto* expr = selected->expr;
        if(expr->isTypeDependent()) {
            return;
        }
        auto* cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(body.parent(expr));
        bool read = cast && cast->getCastKind() == clang::CK_LValueToRValue;
        auto type = expr->getType();
        if(type->isVoidType()) {
            returned = type;
        } else if(expr->isGLValue()) {
            auto promoted = body.promoted_read(context, expr);
            if(read) {
                returned = promoted.isNull() ? type.getUnqualifiedType() : promoted;
            } else if(expr->refersToBitField() || !options.CPlusPlus) {
                return;
            } else {
                returned = expr->isLValue() ? context.getLValueReferenceType(type)
                                            : context.getRValueReferenceType(type);
            }
        } else if(type->isArrayType()) {
            return;
        } else {
            // A const object calls the const overloads.
            returned = type->isRecordType() ? type : type.getUnqualifiedType();
        }
        // LIMITATION: the temporaries the expression creates end when the
        // new function returns, before the rest of the caller's full
        // expression: a destructor with effects of its own (a lock's) runs
        // earlier.
        // A C compound literal lives as long as the block it is in.
        bool literal = false;
        Body::for_each_expr(expr, [&](const clang::Expr* node) {
            auto* compound = llvm::dyn_cast<clang::CompoundLiteralExpr>(node);
            literal |= compound && !compound->isFileScope();
        });
        if(!returned->isVoidType() &&
           (body.dangles(expr, returned) || (literal && may_refer(returned)))) {
            return;
        }
        if(returned->isReferenceType()) {
            Body::for_each_expr(expr, [&](const clang::Expr* node) {
                auto* name = llvm::dyn_cast<clang::DeclRefExpr>(node);
                auto* cast =
                    name ? llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(body.parent(name))
                         : nullptr;
                if(name && !(cast && cast->getCastKind() == clang::CK_LValueToRValue)) {
                    referenced.push_back(name->getDecl());
                }
            });
        }
    } else if(all_return) {
        auto declared = inner->getDeclaredReturnType();
        auto* placeholder = declared->getContainedAutoType();
        auto_return = placeholder && !declared.hasQualifiers() &&
                      declared->getAs<clang::AutoType>() &&
                      placeholder->getKeyword() == clang::AutoTypeKeyword::Auto;
        returned = inner->getReturnType();
    } else if(result) {
        returned = result->getType().getUnqualifiedType();
    }

    // The parameters, in the order their variables are declared: a value
    // where the code only reads a number nothing else can write, a
    // reference to const where it only reads anything else, a reference
    // where it writes or keeps it.
    auto locals = survey.captured;
    ranges::sort(locals, [&](const Captured& a, const Captured& b) {
        return unit.before(a.decl->getLocation(), b.decl->getLocation());
    });
    llvm::SmallVector<const clang::ValueDecl*, 8> local_decls;
    for(const auto& local: locals) {
        local_decls.push_back(local.decl);
    }
    llvm::DenseSet<const clang::ValueDecl*> aliased;
    Body::for_each_expr(body.root(), [&](const clang::Expr* node) {
        auto* use = llvm::dyn_cast<clang::DeclRefExpr>(node);
        if(use && ranges::contains(local_decls, use->getDecl())) {
            auto kind = body.use(use);
            if(kind == Use::Bind || kind == Use::Address) {
                aliased.insert(use->getDecl());
            }
        }
    });

    // A free function has no access to the class's private names.
    const clang::DeclContext* access = placement == Placement::Free ? nullptr : record;
    std::vector<clang::QualType> types;
    std::vector<std::string> arguments;
    for(const auto& local: locals) {
        auto type = local.decl->getType();
        auto* var = llvm::dyn_cast<clang::VarDecl>(local.decl);
        bool changed = local.use != Use::Read || ranges::contains(referenced, local.decl);
        // A binding of a reference decomposition names what the reference
        // does.
        auto* binding = llvm::dyn_cast<clang::BindingDecl>(local.decl);
        bool shared = aliased.contains(local.decl) || (var && var->isStaticLocal()) ||
                      type.isVolatileQualified() ||
                      (binding && binding->getDecomposedDecl()->getType()->isReferenceType());
        if(!options.CPlusPlus) {
            if(changed || shared || type->isArrayType()) {
                return;
            }
        } else if(auto* reference = type->getAs<clang::ReferenceType>()) {
            type = context.getLValueReferenceType(reference->getPointeeType());
        } else if(changed) {
            type = context.getLValueReferenceType(type);
        } else if(shared || !type->isScalarType()) {
            type = context.getLValueReferenceType(type.withConst());
        }
        if(local.decl->getName().empty() || (ranges::contains(survey.declared_type, local.decl) &&
                                             !context.hasSameType(type, local.decl->getType()))) {
            return;
        }
        types.push_back(type);
        arguments.push_back(local.decl->getName().str());
    }
    auto parameters = [&](const clang::DeclContext* from) -> std::optional<std::string> {
        std::vector<std::string> spelled;
        for(auto [type, argument]: views::zip(types, arguments)) {
            auto parameter = type_name(context, type, from, at, argument, access);
            if(!parameter) {
                return std::nullopt;
            }
            spelled.push_back(std::move(*parameter));
        }
        return llvm::join(spelled, ", ");
    };
    // A parameter and a declaration at the top of the body cannot share a
    // name.
    for(const auto* stmt: taken_code) {
        auto* declaration = llvm::dyn_cast<clang::DeclStmt>(stmt);
        if(declaration && ranges::any_of(declaration->decls(), [&](const clang::Decl* decl) {
               auto* named = llvm::dyn_cast<clang::NamedDecl>(decl);
               return named && ranges::contains(arguments, named->getName());
           })) {
            return;
        }
    }

    auto call = std::format("{}({})", name, llvm::join(arguments, ", "));
    auto declarator = [&](llvm::StringRef qualifier,
                          const clang::DeclContext* from) -> std::optional<std::string> {
        auto spelled = parameters(from);
        if(!spelled) {
            return std::nullopt;
        }
        auto head = std::format("{}{}({})", qualifier, name, *spelled);
        if(auto_return) {
            return "auto " + head;
        }
        return type_name(context, returned, from, at, head, access);
    };
    std::string qualifiers;
    if(!is_static && method->isConst()) {
        qualifiers += " const";
    }
    if(!is_static && method->isVolatile()) {
        qualifiers += " volatile";
    }
    std::string specifiers;
    if(placement != Placement::Free && is_static) {
        specifiers += "static ";
    }
    // A lambda is constexpr by itself where it can be; the enclosing
    // function says what the code must be.
    if(outer->isConstexpr()) {
        specifiers += outer->isConsteval() ? "consteval " : "constexpr ";
    }

    auto indent = line_indent(content, *insertion);
    auto inner_indent =
        placement == Placement::InClass ? std::string("    ") : indent.str() + "    ";
    std::string code;
    if(selected->expr) {
        auto text = content.substr(selected->range.begin, selected->range.length());
        code = returned->isVoidType() ? std::format("{}{};", inner_indent, text)
                                      : std::format("{}return {};", inner_indent, text);
    } else {
        code = reindented(unit, selected->range, inner_indent);
        if(result) {
            code += std::format("\n{}return {};", inner_indent, result->getName());
        }
    }

    std::vector<TextReplacement> edits;
    auto define = [&](llvm::StringRef head, llvm::StringRef base) {
        return std::format("{}{} {{\n{}\n{}}}", head, qualifiers, code, base);
    };
    if(placement == Placement::InClass) {
        // The class body's indentation would go into a raw string's lines.
        const auto& raw = focus.lexical().raw_strings;
        if(ranges::any_of(raw, [&](LocalSourceRange string) {
               return overlaps(string, selected->range) &&
                      content.slice(string.begin, string.end).contains('\n');
           })) {
            return;
        }
        auto head = declarator("", record);
        if(!head) {
            return;
        }
        auto member =
            insert_members(unit, record, Member{clang::AS_private, define(specifiers + *head, "")});
        if(!member || !same_macros(unit, selected->range, member->range.begin)) {
            return;
        }
        edits.push_back(std::move(*member));
    } else {
        if(!same_macros(unit, selected->range, *insertion)) {
            return;
        }
        std::string prefix;
        if(placement == Placement::Free) {
            prefix = !options.CPlusPlus ? (ctx.focus_is_header ? "static inline " : "static ")
                                        : (ctx.focus_is_header ? "inline " : "static ");
        } else if(outer->isInlineSpecified()) {
            prefix = "inline ";
        }
        if(outer->isConstexpr()) {
            prefix += outer->isConsteval() ? "consteval " : "constexpr ";
        }
        auto qualifier = placement == Placement::OutOfLine ? qualifier_at(record, scope) : "";
        auto head = declarator(qualifier, opened.empty() ? scope : opened.front());
        if(!head) {
            return;
        }
        auto heads = placement == Placement::OutOfLine ? template_heads(unit, outer, scope) : "";
        auto definition = define(heads + prefix + *head, indent);
        for(const auto* ns: opened) {
            definition = std::format("{}namespace{} {{\n{}{}\n{}}}",
                                     ns->isInline() ? "inline " : "",
                                     ns->isAnonymousNamespace() ? "" : " " + ns->getName().str(),
                                     indent,
                                     definition,
                                     indent);
        }
        if(begins_line(content, *insertion)) {
            definition = std::format("{}{}\n\n", indent, definition);
        } else {
            definition += ' ';
        }
        if(placement == Placement::OutOfLine) {
            auto declared = declarator("", record);
            if(!declared) {
                return;
            }
            // LIMITATION: the declaration goes into the class body, which
            // must be in this file: a source defining the functions of a
            // class a header defines extracts no code needing the class.
            // What its types name must be declared before it.
            NamedBefore named(unit, record->getBraceRange().getEnd());
            for(auto type: types) {
                named.TraverseType(type);
            }
            named.TraverseType(returned);
            if(!named.declared) {
                return;
            }
            auto member =
                insert_members(unit,
                               record,
                               Member{clang::AS_private,
                                      std::format("{}{}{};", specifiers, *declared, qualifiers)});
            if(!member) {
                return;
            }
            edits.push_back(std::move(*member));
        }
        edits.push_back({
            {*insertion, *insertion},
            std::move(definition)
        });
    }

    std::string replacement;
    if(selected->expr) {
        replacement = separated(content, selected->range, call);
    } else if(all_return && returned->isVoidType()) {
        bool ends_body = selected->block == outer->getBody() && inner == outer &&
                         selected->last == selected->block->body_back();
        replacement =
            ends_body
                ? call + ";"
                : std::format("{};\n{}return;", call, line_indent(content, selected->range.begin));
    } else if(all_return) {
        replacement = std::format("return {};", call);
    } else if(result) {
        auto declared = focus.written_range({result->getOuterLocStart(), result->getLocation()});
        if(!declared) {
            return;
        }
        replacement = std::format("{} = {};", content.slice(declared->begin, declared->end), call);
    } else {
        replacement = call + ";";
    }
    edits.push_back({selected->range, std::move(replacement)});
    out.push_back(CodeAction{
        .title = std::format("Extract into function '{}'", name),
        .kind = action_kind::extract_function,
        .edits = std::move(edits),
    });
}

}  // namespace clice::feature::action
