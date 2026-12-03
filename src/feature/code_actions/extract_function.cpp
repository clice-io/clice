module clice;

import :compile.compilation;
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

/// Statements `first` through `last` of `block`, when no macro writing
/// them writes a statement around them too.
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
/// expression.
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
    // A name stays as written.
    if(!expr || llvm::isa<clang::DeclRefExpr>(expr->IgnoreParens()) || expr->hasPlaceholderType()) {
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
    bool written = false;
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

    /// What a lambda captures by reference it may change.
    bool TraverseLambdaExpr(clang::LambdaExpr* lambda) {
        for(const auto& capture: lambda->captures()) {
            if(capture.capturesThis()) {
                uses_this = true;
            } else if(capture.capturesVariable() && capture.getCaptureKind() == clang::LCK_ByRef &&
                      !inside(capture.getCapturedVar())) {
                capture_variable(capture.getCapturedVar(), true);
            }
        }
        return in_function([&] { return Base::TraverseLambdaExpr(lambda); });
    }

    /// The members of a local class run apart from the code around them.
    bool TraverseDecl(clang::Decl* decl) {
        if(!llvm::isa_and_present<clang::FunctionDecl>(decl)) {
            return Base::TraverseDecl(decl);
        }
        return in_function([&] { return Base::TraverseDecl(decl); });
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

    bool TraverseSwitchStmt(clang::SwitchStmt* selection) {
        switches += 1;
        auto result = Base::TraverseSwitchStmt(selection);
        switches -= 1;
        return result;
    }

    bool VisitStmt(clang::Stmt* stmt) {
        auto* expr = llvm::dyn_cast<clang::Expr>(stmt);
        broken |= expr && expr->containsErrors();
        suspends |= functions == 0 && llvm::isa<clang::CoreturnStmt,
                                                clang::CoroutineSuspendExpr,
                                                clang::DependentCoawaitExpr>(stmt);
        return true;
    }

    bool VisitCXXThisExpr(clang::CXXThisExpr*) {
        uses_this |= functions == 0;
        return true;
    }

    bool VisitDeclRefExpr(clang::DeclRefExpr* name) {
        refer(name->getDecl(), name);
        return true;
    }

    bool VisitMemberExpr(clang::MemberExpr* member) {
        note_access(member->getMemberDecl());
        return true;
    }

    bool VisitTagTypeLoc(clang::TagTypeLoc loc) {
        refer(loc.getDecl(), nullptr);
        return true;
    }

    bool VisitTypedefTypeLoc(clang::TypedefTypeLoc loc) {
        refer(loc.getDecl(), nullptr);
        return true;
    }

    bool VisitReturnStmt(clang::ReturnStmt*) {
        returns |= functions == 0;
        return true;
    }

    bool VisitBreakStmt(clang::BreakStmt*) {
        leaves |= functions == 0 && loops == 0 && switches == 0;
        return true;
    }

    bool VisitContinueStmt(clang::ContinueStmt*) {
        leaves |= functions == 0 && loops == 0;
        return true;
    }

    bool VisitSwitchCase(clang::SwitchCase*) {
        leaves |= functions == 0 && switches == 0;
        return true;
    }

    bool VisitGotoStmt(clang::GotoStmt* jump) {
        leaves |= functions == 0 && !inside(jump->getLabel());
        return true;
    }

    bool VisitIndirectGotoStmt(clang::IndirectGotoStmt*) {
        leaves = true;
        return true;
    }

    template <typename Traverse>
    bool in_loop(Traverse traverse) {
        loops += 1;
        auto result = traverse();
        loops -= 1;
        return result;
    }

    template <typename Traverse>
    bool in_function(Traverse traverse) {
        functions += 1;
        auto result = traverse();
        functions -= 1;
        return result;
    }

    void capture_variable(const clang::ValueDecl* decl, bool written) {
        auto found = ranges::find(captured, decl, &Captured::decl);
        if(found == captured.end()) {
            captured.push_back({decl, written});
        } else {
            found->written |= written;
        }
    }

    void refer(const clang::NamedDecl* decl, const clang::DeclRefExpr* name) {
        const auto* context = decl->getDeclContext();
        if(context->isFunctionOrMethod()) {
            if(name && !inside(decl) && llvm::isa<clang::VarDecl, clang::BindingDecl>(decl)) {
                capture_variable(llvm::cast<clang::ValueDecl>(decl), body.written(name));
            }
            return;
        }
        // A class's member a name finds unqualified is found through the
        // class's scope.
        while(llvm::isa<clang::EnumDecl>(context)) {
            context = context->getParent();
        }
        if(auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(context);
           record && !record->isLambda()) {
            needs_class |= !name || !name->hasQualifier();
            note_access(decl);
        }
    }

    void note_access(const clang::NamedDecl* decl) {
        auto access = decl->getAccess();
        private_member |= access != clang::AS_public && access != clang::AS_none;
    }

    CompilationUnit& unit;
    const Body& body;
    clang::SourceRange source;

    std::vector<Captured> captured;

    /// Within the bodies of lambdas and local classes' members.
    std::uint32_t functions = 0;
    std::uint32_t loops = 0;
    std::uint32_t switches = 0;

    bool uses_this = false;
    bool needs_class = false;
    bool private_member = false;
    bool returns = false;
    bool leaves = false;
    bool suspends = false;
    bool broken = false;
};

/// Whether the code after the selection names a declaration of it.
struct Later : clang::RecursiveASTVisitor<Later> {
    Later(const Survey& survey) : survey(survey) {}

    bool VisitDeclRefExpr(clang::DeclRefExpr* name) {
        return note(name->getDecl());
    }

    bool VisitTagTypeLoc(clang::TagTypeLoc loc) {
        return note(loc.getDecl());
    }

    bool VisitTypedefTypeLoc(clang::TypedefTypeLoc loc) {
        return note(loc.getDecl());
    }

    bool VisitGotoStmt(clang::GotoStmt* jump) {
        return note(jump->getLabel());
    }

    bool note(const clang::NamedDecl* decl) {
        used |= survey.inside(decl);
        return !used;
    }

    const Survey& survey;
    bool used = false;
};

/// Whether a `goto` outside the selection jumps to a label inside it.
bool entered_by_goto(const Survey& survey, const clang::Stmt* stmt) {
    if(auto* jump = llvm::dyn_cast<clang::GotoStmt>(stmt);
       jump && survey.inside(jump->getLabel()) && !survey.within(jump->getGotoLoc())) {
        return true;
    }
    return ranges::any_of(stmt->children(), [&](const clang::Stmt* child) {
        return child && entered_by_goto(survey, child);
    });
}

/// Whether a line of `range` holds a preprocessor directive.
bool holds_directive(llvm::StringRef content, LocalSourceRange range) {
    for(auto offset = line_begin(content, range.begin); offset < range.end;) {
        auto end = line_end(content, offset);
        if(content.slice(offset, end).ltrim().starts_with("#")) {
            return true;
        }
        offset = end;
    }
    return false;
}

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
    auto focus = unit.focus_file();
    auto content = focus.content();
    if(!selected || holds_directive(content, selected->range)) {
        return;
    }

    // The statements taken, the expression alone for one.
    const clang::Stmt* expression = selected->expr;
    auto taken_code = selected->expr
                          ? llvm::ArrayRef(expression)
                          : body.statements(selected->block, selected->first, selected->last);
    Survey survey(unit, body, selected->source);
    for(const auto* stmt: taken_code) {
        survey.TraverseStmt(const_cast<clang::Stmt*>(stmt));
    }
    if(survey.broken || survey.leaves || survey.suspends || entered_by_goto(survey, body.root()) ||
       !ranges::all_of(taken_code, [&](const clang::Stmt* stmt) { return closed(unit, stmt); })) {
        return;
    }
    // Nothing after the selection may name what it declares.
    if(!selected->expr) {
        Later later(survey);
        auto statements = selected->block->body();
        for(const auto* child: llvm::make_range(std::next(ranges::find(statements, selected->last)),
                                                statements.end())) {
            later.TraverseStmt(const_cast<clang::Stmt*>(child));
        }
        if(later.used) {
            return;
        }
    }
    // Every path of the statements returns, or none does.
    bool all_return = false;
    if(survey.returns) {
        all_return = !selected->expr && !ranges::all_of(taken_code, falls_through);
        if(!all_return) {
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
    bool is_static = !survey.uses_this || method->isStatic();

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
    auto at = written_declaration(outer)->getBeginLoc();
    auto name = fresh_name(unit, "extracted", {0, static_cast<std::uint32_t>(content.size())});

    // An expression's value is returned, and the object an lvalue names
    // where it is used as one, by reference.
    clang::QualType returned = context.VoidTy;
    if(selected->expr) {
        const auto* expr = selected->expr;
        auto* cast = llvm::dyn_cast_or_null<clang::ImplicitCastExpr>(body.parent(expr));
        auto type = expr->getType();
        if(expr->isTypeDependent()) {
            return;
        }
        if(type->isVoidType() || !expr->isGLValue() ||
           (cast && cast->getCastKind() == clang::CK_LValueToRValue)) {
            returned = type->isVoidType() ? type : type.getUnqualifiedType();
        } else if(!options.CPlusPlus || expr->refersToBitField()) {
            return;
        } else {
            returned = expr->isLValue() ? context.getLValueReferenceType(type)
                                        : context.getRValueReferenceType(type);
        }
    } else if(all_return) {
        returned = inner->getReturnType();
    }
    auto declared = inner->getDeclaredReturnType();
    auto* placeholder = declared->getContainedAutoType();
    bool auto_return = all_return && placeholder && !declared.hasQualifiers() &&
                       declared->getAs<clang::AutoType>() &&
                       placeholder->getKeyword() == clang::AutoTypeKeyword::Auto;

    // The parameters, in the order their variables are declared: a
    // reference where the code writes it, else a value for a scalar and a
    // reference to const for anything else.
    auto locals = survey.captured;
    ranges::sort(locals, [&](const Captured& a, const Captured& b) {
        return unit.before(a.decl->getLocation(), b.decl->getLocation());
    });
    // A free function has no access to the class's private names.
    const clang::DeclContext* access = placement == Placement::Free ? nullptr : record;
    std::vector<clang::QualType> types;
    std::vector<std::string> arguments;
    for(const auto& local: locals) {
        auto type = local.decl->getType();
        if(!options.CPlusPlus) {
            if(local.written || type->isArrayType()) {
                return;
            }
        } else if(auto* reference = type->getAs<clang::ReferenceType>()) {
            type = context.getLValueReferenceType(reference->getPointeeType());
        } else if(local.written) {
            type = context.getLValueReferenceType(type);
        } else if(!type->isScalarType()) {
            type = context.getLValueReferenceType(type.withConst());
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
    // A lambda is constexpr by itself where it can be; the enclosing
    // function says what the code must be.
    std::string constant;
    if(outer->isConstexpr()) {
        constant = outer->isConsteval() ? "consteval " : "constexpr ";
    }
    std::string specifiers = placement != Placement::Free && is_static ? "static " : "";
    specifiers += constant;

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
    }

    std::vector<TextReplacement> edits;
    auto define = [&](llvm::StringRef head, llvm::StringRef base) {
        return std::format("{}{} {{\n{}\n{}}}", head, qualifiers, code, base);
    };
    if(placement == Placement::InClass) {
        auto head = declarator("", record);
        if(!head) {
            return;
        }
        auto member =
            insert_members(unit, record, Member{clang::AS_private, define(specifiers + *head, "")});
        if(!member || member->file != unit.focus_file().file()) {
            return;
        }
        edits.push_back(std::move(member->replacement));
    } else {
        std::string prefix;
        if(placement == Placement::Free) {
            prefix = !options.CPlusPlus ? (ctx.focus_is_header ? "static inline " : "static ")
                                        : (ctx.focus_is_header ? "inline " : "static ");
        } else if(outer->isInlineSpecified()) {
            prefix = "inline ";
        }
        auto qualifier = placement == Placement::OutOfLine ? qualifier_at(record, scope) : "";
        auto head = declarator(qualifier, scope);
        if(!head) {
            return;
        }
        auto heads = placement == Placement::OutOfLine ? template_heads(unit, outer, scope) : "";
        auto definition = define(heads + prefix + constant + *head, indent);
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
            auto member =
                insert_members(unit,
                               record,
                               Member{clang::AS_private,
                                      std::format("{}{}{};", specifiers, *declared, qualifiers)});
            if(!member || member->file != unit.focus_file().file()) {
                return;
            }
            edits.push_back(std::move(member->replacement));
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
