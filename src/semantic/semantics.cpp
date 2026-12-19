module clice;

import :compile.compilation;
import :semantic.decls;
import :semantic.template_resolver;
import :semantic.semantics;
import :semantic.types;

namespace clice {

SemanticNode::Kind SemanticNode::kind() const {
    if(auto macro = std::get_if<const MacroRef*>(&storage)) {
        switch((*macro)->kind) {
            case MacroRef::Kind::Def: return Kind::MacroDefine;
            case MacroRef::Kind::Ref: return Kind::MacroReference;
            case MacroRef::Kind::Undef: return Kind::MacroUndef;
        }
    }

    /// The variant alternatives before the macro slot map 1:1 onto Kind; the
    /// slots after it are shifted by the two extra macro kinds.
    constexpr std::size_t macro_slot = 9;
    auto index = storage.index();
    if(index < macro_slot) {
        return static_cast<Kind>(index);
    }
    return static_cast<Kind>(index + 2);
}

clang::SourceRange SemanticNode::source_range() const {
    return visit([](const auto& value) -> clang::SourceRange {
        using T = std::remove_cvref_t<decltype(value)>;
        if constexpr(std::same_as<T, const MacroRef*>) {
            return clang::SourceRange(value->loc);
        } else if constexpr(std::same_as<T, const Include*>) {
            return clang::SourceRange(value->location);
        } else if constexpr(std::same_as<T, const Import*>) {
            if(!value->name_locations.empty()) {
                return clang::SourceRange(value->location, value->name_locations.back());
            }
            return clang::SourceRange(value->location);
        } else if constexpr(std::same_as<T, const LexicalInfo::ModuleDeclaration*> ||
                            std::same_as<T, const LexicalInfo::Comment*>) {
            /// Lexical payloads carry file offsets, not SourceLocations.
            return clang::SourceRange();
        } else if constexpr(std::same_as<T, const clang::Attr*>) {
            return value->getRange();
        } else if constexpr(std::is_pointer_v<T>) {
            return value->getSourceRange();
        } else {
            return value.getSourceRange();
        }
    });
}

clang::DynTypedNode SemanticNode::dyn_typed() const {
    assert(is_ast() && "dyn_typed is only valid for AST nodes");
    return visit([](const auto& value) -> clang::DynTypedNode {
        using T = std::remove_cvref_t<decltype(value)>;
        if constexpr(std::same_as<T, const MacroRef*> || std::same_as<T, const Include*> ||
                     std::same_as<T, const Import*> ||
                     std::same_as<T, const LexicalInfo::ModuleDeclaration*> ||
                     std::same_as<T, const LexicalInfo::Comment*>) {
            std::unreachable();
        } else if constexpr(std::is_pointer_v<T>) {
            return clang::DynTypedNode::create(*value);
        } else {
            return clang::DynTypedNode::create(value);
        }
    });
}

bool should_ignore_token(TokenKind kind) {
    switch(kind) {
        // Even "attached" comments are not considered part of a node's range.
        case clang::tok::comment:
        case clang::tok::eod:
        // The AST doesn't directly store locations for terminating semicolons.
        case clang::tok::semi:
        // We don't have locations for cvr-qualifiers: see QualifiedTypeLoc.
        case clang::tok::kw_const:
        case clang::tok::kw_volatile:
        case clang::tok::kw_restrict: return true;
        default: return false;
    }
}

namespace {

/// An Objective-C method's own `self` or `_cmd`.
bool objc_method_parameter(const clang::VarDecl* var) {
    return llvm::isa<clang::ImplicitParamDecl>(var) &&
           llvm::isa<clang::ObjCMethodDecl>(var->getDeclContext());
}

bool is_implicit(const clang::Stmt* statement) {
    // Some Stmts are implicit and shouldn't be traversed, but there's no
    // "implicit" attribute on Stmt/Expr.
    // Unwrap implicit casts first if present (other nodes too?).
    if(auto* ICE = llvm::dyn_cast<clang::ImplicitCastExpr>(statement)) {
        statement = ICE->getSubExprAsWritten();
    }

    // Implicit this in a MemberExpr is not filtered out by RecursiveASTVisitor.
    // It would be nice if RAV handled this (!shouldTraverseImplicitCode()).
    if(auto* CTI = llvm::dyn_cast<clang::CXXThisExpr>(statement)) {
        if(CTI->isImplicit()) {
            return true;
        }
    }

    // Make sure implicit access of anonymous structs don't end up owning tokens.
    if(auto* ME = llvm::dyn_cast<clang::MemberExpr>(statement)) {
        if(auto* FD = llvm::dyn_cast<clang::FieldDecl>(ME->getMemberDecl())) {
            if(FD->isAnonymousStructOrUnion()) {
                // If Base is an implicit CXXThis, then the whole MemberExpr has no
                // tokens. If it's a normal e.g. DeclRef, we treat the MemberExpr like
                // an implicit cast.
                return is_implicit(ME->getBase());
            }
        }
    }

    // Refs to operator() and [] are (almost?) always implicit as part of calls.
    if(auto* DRE = llvm::dyn_cast<clang::DeclRefExpr>(statement)) {
        // An implicit variable (the coroutine promise, range-for holders)
        // has no written name; its references sit on the keyword that
        // desugars to them. Objective-C's `self` and `_cmd` are written.
        if(auto* VD = llvm::dyn_cast<clang::VarDecl>(DRE->getDecl());
           VD && VD->isImplicit() && !objc_method_parameter(VD)) {
            return true;
        }
        // A qualified one names a static call or subscript operator as
        // written: `W::operator()(3)`, `&W::operator[]`.
        if(auto* FD = llvm::dyn_cast<clang::FunctionDecl>(DRE->getDecl());
           FD && !DRE->hasQualifier()) {
            switch(FD->getOverloadedOperator()) {
                case clang::OO_Call:
                case clang::OO_Subscript: return true;
                default: break;
            }
        }
    }

    return false;
}

// The range whose tokens a node takes. Usually just the source range, with
// one exception: MemberExprs to implicitly access anonymous fields should not
// take any tokens for themselves. Given:
//   struct A { struct { int b; }; };
// The clang AST reports the following nodes for an access to b:
//   A().b;
//   [----] MemberExpr, base = A().<anonymous>, member = b
//   [----] MemberExpr: base = A(), member = <anonymous>
//   [-]    CXXConstructExpr
// For our purposes, we don't want the second MemberExpr to own any tokens,
// so we reduce its range to match the CXXConstructExpr.
clang::SourceRange taken_source_range(const SemanticNode& node) {
    if(const auto* ME = node.get<clang::MemberExpr>()) {
        if(!ME->getMemberDecl()->getDeclName()) {
            if(auto* base = ME->getBase()) {
                return taken_source_range(SemanticNode(static_cast<const clang::Stmt*>(base)));
            }
            return clang::SourceRange();
        }
    }
    return node.source_range();
}

}  // namespace

// Builds the Semantics of the focus file: one full traversal of its AST,
// taking expanded tokens innermost-first; a node owns the spelled tokens
// its taken tokens stand for (TokenMap::origin). Finally the preprocessor
// directives (macros, includes, imports) are appended as nodes of their own,
// owning their name tokens.
//
// The traversal maintains a parent stack. Nodes take their tokens when they
// pop, so children get to take parts of their range first, and parents only
// own tokens that no child owned.
//
// Nodes *usually* nest nicely: a child's getSourceRange() lies within the
// parent's, and a node (transitively) owns all tokens in its range.
//
// Exception 1: when declarators nest, *inner* declarator is the *outer* type.
//              e.g. void foo[5](int) is an array of functions.
// To handle this case, declarators are careful to only take the tokens they
// own, rather than take a range and rely on take ordering.
//
// Exception 2: siblings both take the same node.
//              e.g. `int x, y;` produces two sibling VarDecls.
//                    ~~~~~ x
//                    ~~~~~~~~ y
// Here the first ("leftmost") sibling takes the tokens it wants, and the
// other sibling gets what's left. So selecting "int" only includes the left
// VarDecl in the selection tree.
class SemanticsBuilder : public clang::RecursiveASTVisitor<SemanticsBuilder> {
public:
    static void build(Semantics& semantics, CompilationUnit& unit, SemanticsOptions options) {
        SemanticsBuilder builder(semantics, unit, options);
        if(options.written) {
            for(const auto* decl: *options.written) {
                if(!builder.canIgnoreChildDeclWhileTraversingDeclContext(decl)) {
                    builder.TraverseDecl(const_cast<clang::Decl*>(decl));
                }
            }
        } else {
            builder.TraverseAST(unit.context());
        }
        if(options.all_files) {
            builder.traverse_instantiations();
        }
        assert(builder.stack.size() == 1 && "Unpaired push/pop?");
        builder.append_directives();
        builder.finalize();
    }

    /// RAV reaches into an implicitly instantiated variable template only
    /// when asked to; the instantiation roots ask.
    bool shouldVisitTemplateInstantiations() const {
        return visiting_root != nullptr;
    }

    // We traverse all "well-behaved" nodes the same way:
    //  - push the node onto the stack
    //  - traverse its children recursively
    //  - pop it from the stack, taking its untaken tokens
    //
    // Two categories of nodes are not "well-behaved":
    //  - those without source range information, we don't record those
    //  - those that can't be stored in SemanticNode.
    bool TraverseDecl(clang::Decl* X) {
        // Skipped, not ended: a traversal ending inside a statement leaves
        // the nodes of the statements around it pushed.
        if(options.all_files && unit.stopped()) {
            return true;
        }

        if(auto* tu = llvm::dyn_cast_if_present<clang::TranslationUnitDecl>(X)) {
            /// The TU decl is not stored; its children become roots.
            if(!options.all_files) {
                for(auto decl: unit.top_level_decls()) {
                    if(!TraverseDecl(decl)) {
                        return false;
                    }
                }
                return true;
            }

            // The declarations this unit parsed: noload_decls leaves those of
            // the modules it imports and of the precompiled header it loads
            // on disk, indexed by their own units — loading them costs a
            // deserialization of whole interfaces, and their headers would
            // ride in every importer's index. A pass that loaded them
            // already (clang-tidy's) left them in the list.
            for(auto* decl: tu->noload_decls()) {
                if(decl->isFromASTFile()) {
                    continue;
                }
                if(!canIgnoreChildDeclWhileTraversingDeclContext(decl) && !TraverseDecl(decl)) {
                    return false;
                }
            }
            return true;
        }

        // What a property synthesizes is declared by no code: the instance
        // variable, whose name an @synthesize holds, and the accessors it
        // declares in the @implementation, at the places of the declaration
        // they copy; an @synthesize written defines them in the index.
        if(auto* ivar = llvm::dyn_cast_if_present<clang::ObjCIvarDecl>(X);
           ivar && ivar->getSynthesize()) {
            return true;
        }
        if(auto* method = llvm::dyn_cast_if_present<clang::ObjCMethodDecl>(X);
           method && method->isSynthesizedAccessorStub()) {
            return true;
        }

        // Base::TraverseDecl will suppress children, but not this node itself.
        if(X && X->isImplicit()) {
            if(auto* block = llvm::dyn_cast<clang::StaticAssertDecl>(X)) {
                return TraverseStmt(block->getAssertExpr());
            }
            // Most implicit nodes have only implicit children and can be skipped.
            // However there are exceptions (`void foo(Concept auto x)`), and
            // the base implementation knows how to find them.
            return Base::TraverseDecl(X);
        }

        if(!X) {
            return true;
        }

        // An instantiation inside another one — a member function of a
        // local class inside its function — is a root of its own.
        if(visiting_root && X != visiting_root && root_set.contains(X)) {
            return true;
        }

        if(const auto* binding = llvm::dyn_cast<clang::BindingDecl>(X)) {
            // Namespace-scope bindings are also members of the enclosing
            // DeclContext, so the visitor reaches them twice: through the
            // context iteration and through DecompositionDecl's explicit
            // bindings loop. Record them only under their DecompositionDecl.
            std::uint32_t parent = stack.back();
            if(parent == Semantics::invalid ||
               semantics.nodes[parent].node.get<clang::Decl>() != binding->getDecomposedDecl()) {
                return true;
            }
        }

        // An instantiation subtree reuses the pattern's source locations, so
        // nothing under it is written here. The explicit instantiation
        // directive behind one is a written decl of its own
        // (ExplicitInstantiationDecl); the instantiated members arrive as
        // top-level decls of their own, carrying the directive's
        // specialization kind but written nowhere.
        bool head = decls::is_instantiation(X);
        if(head) {
            instantiation_depth += 1;
        }
        auto outer_body = skipped_body;
        if(auto* function = llvm::dyn_cast<clang::FunctionDecl>(X);
           function && !options.every_body && !visiting_root &&
           function->doesThisDeclarationHaveABody()) {
            if(!unit.indexes_bodies(function->getLocation())) {
                skipped_body = function->getBody();
            }
        }
        bool ret = traverse_node(SemanticNode(static_cast<const clang::Decl*>(X)), [&] {
            // RAV leaves out the condition of `explicit(cond)`, written on the
            // first declaration only — every redeclaration reports it.
            if(auto* function = llvm::dyn_cast<clang::FunctionDecl>(X);
               function && function->isFirstDecl()) {
                if(auto* condition = clang::ExplicitSpecifier::getFromDecl(function).getExpr()) {
                    if(!TraverseStmt(condition)) {
                        return false;
                    }
                }
            }
            // Clang attaches `counted_by` / `sized_by` only to `FieldDecl::getType()`,
            // leaving `TypeSourceInfo` untouched, so `TraverseTypeLoc` never sees it.
            if(auto* field = llvm::dyn_cast<clang::FieldDecl>(X)) {
                if(const auto* counted = field->getType()->getAs<clang::CountAttributedType>()) {
                    if(auto* count = counted->getCountExpr(); count && !TraverseStmt(count)) {
                        return false;
                    }
                }
            }
            return Base::TraverseDecl(X);
        });
        skipped_body = outer_body;
        if(head) {
            instantiation_depth -= 1;
        }
        return ret;
    }

    bool TraverseLambdaExpr(clang::LambdaExpr* S, DataRecursionQueue* queue = nullptr) {
        if(!Base::TraverseLambdaExpr(S, queue)) {
            return false;
        }
        // The attributes written on the lambda belong to its call operator,
        // a declaration RAV never visits.
        for(auto* attr: S->getCallOperator()->attrs()) {
            if(!TraverseAttr(attr)) {
                return false;
            }
        }
        return true;
    }

    bool TraverseTypeLoc(clang::TypeLoc X, bool traverse_qualifier = true) {
        if(!X) {
            return true;
        }

        return traverse_node(SemanticNode(X),
                             [&] { return Base::TraverseTypeLoc(X, traverse_qualifier); });
    }

    /// `using Base::Base` names the inherited constructors, as a constructor
    /// declaration's name does its constructor: the class written there is
    /// no mention of its own.
    bool TraverseDeclarationNameInfo(clang::DeclarationNameInfo X) {
        if(X.getName().getNameKind() == clang::DeclarationName::CXXConstructorName) {
            return true;
        }
        return Base::TraverseDeclarationNameInfo(X);
    }

    bool TraverseTemplateArgumentLoc(const clang::TemplateArgumentLoc& X) {
        return traverse_node(SemanticNode(X), [&] { return Base::TraverseTemplateArgumentLoc(X); });
    }

    bool TraverseNestedNameSpecifierLoc(clang::NestedNameSpecifierLoc X) {
        if(!X) {
            return true;
        }

        return traverse_node(SemanticNode(X),
                             [&] { return Base::TraverseNestedNameSpecifierLoc(X); });
    }

    bool TraverseConstructorInitializer(clang::CXXCtorInitializer* X) {
        if(!X || skipped_body) {
            return true;
        }

        return traverse_node(SemanticNode(static_cast<const clang::CXXCtorInitializer*>(X)),
                             [&] { return Base::TraverseConstructorInitializer(X); });
    }

    bool TraverseCXXBaseSpecifier(const clang::CXXBaseSpecifier& X) {
        return traverse_node(SemanticNode(&X), [&] { return Base::TraverseCXXBaseSpecifier(X); });
    }

    bool TraverseAttr(clang::Attr* X) {
        // An implicit attribute, as the inheritance model MSVC targets give a
        // class whose member pointers are formed, is written nowhere.
        if(!X || X->isImplicit()) {
            return true;
        }

        return traverse_node(SemanticNode(static_cast<const clang::Attr*>(X)),
                             [&] { return Base::TraverseAttr(X); });
    }

    bool TraverseConceptReference(clang::ConceptReference* X) {
        if(!X) {
            return true;
        }

        return traverse_node(SemanticNode(static_cast<const clang::ConceptReference*>(X)),
                             [&] { return Base::TraverseConceptReference(X); });
    }

    // Stmt is the same, but this form allows the data recursion optimization.
    bool dataTraverseStmtPre(clang::Stmt* X) {
        if(!X || is_implicit(X) || X == skipped_body) {
            return false;
        }

        push(SemanticNode(static_cast<const clang::Stmt*>(X)));
        if(should_skip_children(X)) {
            pop();
            return false;
        }

        return true;
    }

    bool dataTraverseStmtPost(clang::Stmt* X) {
        pop();
        return true;
    }

    bool TraverseAttributedTypeLoc(clang::AttributedTypeLoc TL, bool traverse_qualifier = true) {
        if(auto* attr = const_cast<clang::Attr*>(TL.getAttr())) {
            if(!TraverseAttr(attr)) {
                return false;
            }
        }
        return Base::TraverseAttributedTypeLoc(TL, traverse_qualifier);
    }

    // QualifiedTypeLoc is handled strangely in RecursiveASTVisitor: the derived
    // TraverseTypeLoc is not called for the inner UnqualTypeLoc.
    // This means we'd never see 'int' in 'const int'! Work around that here.
    // (The reason for the behavior is to avoid traversing the nested Type twice,
    // but we ignore TraverseType anyway).
    bool TraverseQualifiedTypeLoc(clang::QualifiedTypeLoc QX, bool traverse_qualifier = true) {
        return traverse_node(SemanticNode(static_cast<clang::TypeLoc>(QX)), [&] {
            return TraverseTypeLoc(QX.getUnqualifiedLoc(), traverse_qualifier);
        });
    }

    bool TraverseType(clang::QualType, bool = true) {
        return true;
    }

    // Uninteresting parts of the AST that don't have locations within them.
    bool TraverseNestedNameSpecifier(clang::NestedNameSpecifier) {
        return true;
    }

    // The DeclStmt for the loop variable reports a range covering the whole
    // range inside the parens, this causes the range-init expression to not be hit.
    // Traverse the loop VarDecl instead, which has the right source range.
    bool TraverseCXXForRangeStmt(clang::CXXForRangeStmt* S) {
        return traverse_node(SemanticNode(static_cast<const clang::Stmt*>(S)), [&] {
            return TraverseStmt(S->getInit()) && TraverseDecl(S->getLoopVariable()) &&
                   TraverseStmt(S->getRangeInit()) && TraverseStmt(S->getBody());
        });
    }

    // RAV skips a statement's attributes (`[[assume(expr)]];`).
    bool TraverseAttributedStmt(clang::AttributedStmt* S, DataRecursionQueue* = nullptr) {
        return traverse_node(SemanticNode(static_cast<const clang::Stmt*>(S)), [&] {
            for(auto* attr: S->getAttrs()) {
                if(!TraverseAttr(const_cast<clang::Attr*>(attr))) {
                    return false;
                }
            }
            return TraverseStmt(S->getSubStmt());
        });
    }

    // RAV hands a property's class receiver (`Shape.count`) over as a type
    // location whose data lives in its own stack frame; the expression
    // names the class itself.
    bool TraverseObjCPropertyRefExpr(clang::ObjCPropertyRefExpr* E, DataRecursionQueue* = nullptr) {
        return traverse_node(SemanticNode(static_cast<const clang::Stmt*>(E)),
                             [&] { return !E->isObjectReceiver() || TraverseStmt(E->getBase()); });
    }

    // RAV leaves out the variable an @catch catches into.
    bool TraverseObjCAtCatchStmt(clang::ObjCAtCatchStmt* S, DataRecursionQueue* = nullptr) {
        return traverse_node(SemanticNode(static_cast<const clang::Stmt*>(S)), [&] {
            return TraverseDecl(S->getCatchParamDecl()) && TraverseStmt(S->getCatchBody());
        });
    }

    // OpaqueValueExpr blocks traversal, we must explicitly traverse it.
    bool TraverseOpaqueValueExpr(clang::OpaqueValueExpr* E) {
        return traverse_node(SemanticNode(static_cast<const clang::Stmt*>(E)),
                             [&] { return TraverseStmt(E->getSourceExpr()); });
    }

    // We only want to traverse the *syntactic form* to understand the selection.
    bool TraversePseudoObjectExpr(clang::PseudoObjectExpr* E) {
        return traverse_node(SemanticNode(static_cast<const clang::Stmt*>(E)),
                             [&] { return TraverseStmt(E->getSyntacticForm()); });
    }

    // Override child traversal for certain node types.
    using RecursiveASTVisitor::getStmtChildren;

    // PredefinedExpr like __func__ has a StringLiteral child for its value.
    // It's not written, so don't traverse it.
    clang::Stmt::child_range getStmtChildren(clang::PredefinedExpr*) {
        return {clang::StmtIterator{}, clang::StmtIterator{}};
    }

private:
    using Base = RecursiveASTVisitor<SemanticsBuilder>;

    void traverse_instantiations() {
        if(options.instantiations.empty()) {
            return;
        }
        for(const auto* decl: unit.instantiations()) {
            if(!llvm::isa<clang::CXXRecordDecl>(decl)) {
                root_set.insert(decl);
            }
        }
        // An implicit definition skips the head that flags its nodes.
        instantiation_depth += 1;
        for(const auto* decl: options.instantiations) {
            if(unit.stopped()) {
                break;
            }
            visiting_root = decl;
            options.enter(decl);
            TraverseDecl(const_cast<clang::Decl*>(decl));
            options.leave(decl);
        }
        instantiation_depth -= 1;
        visiting_root = nullptr;
    }

    SemanticsBuilder(Semantics& semantics, CompilationUnit& unit, SemanticsOptions options) :
        semantics(semantics), unit(unit), options(options) {
        focus_fid = unit.focus_file().file();

        // Token ownership serves the focus file's features; the whole-TU
        // shape reads no tokens.
        if(!options.all_files) {
            auto& tokens = unit.focus_file().tokens();
            semantics.tokens = tokens.spelled();
            semantics.pp_ignored = tokens.preprocessed_away();
            taken.resize(tokens.expanded().size());
            taken_preamble.resize(tokens.spelled().size());
        }

        stack.push_back(Semantics::invalid);
    }

    template <typename Func>
    bool traverse_node(SemanticNode node, const Func& body) {
        push(std::move(node));
        bool ret = body();
        pop();
        return ret;
    }

    // There are certain nodes we want to treat as leaves,
    // although they do have children.
    bool should_skip_children(const clang::Stmt* X) const {
        // UserDefinedLiteral (e.g. 12_i) has two children (12 and _i).
        // Unfortunately the token stream sees 12_i as one token and cannot split it.
        // So we treat UserDefinedLiteral as a leaf node, owning the token.
        return llvm::isa<clang::UserDefinedLiteral>(X);
    }

    // Pushes a node onto the ancestor stack. Pairs with pop().
    // Performs early taking for some nodes (on the earlySourceRange).
    void push(SemanticNode node) {
        auto self = static_cast<std::uint32_t>(semantics.nodes.size());
        semantics.nodes.push_back({std::move(node), stack.back()});
        semantics.nodes.back().flags.in_instantiation = instantiation_depth > 0;
        stack.push_back(self);
        if(options.all_files) {
            options.visit(semantics, self);
            return;
        }
        take_range(early_source_range(semantics.nodes[self].node), self);
    }

    // Pops a node off the ancestor stack, takes its tokens and seals its
    // subtree extent. The whole-TU shape drops the node instead, its subtree
    // visited, and takes no tokens: it only feeds the index build, which
    // never queries token ownership, and taking them would cost every PCH
    // build, which runs a whole-TU pass over the preamble unit, its entire
    // expanded stream.
    void pop() {
        std::uint32_t self = stack.back();
        stack.pop_back();
        if(options.all_files) {
            assert(self + 1 == semantics.nodes.size() && "a visited node outlived its subtree");
            semantics.nodes.pop_back();
            return;
        }
        take_tokens_for(semantics.nodes[self].node, self);
        semantics.nodes[self].subtree_end = static_cast<std::uint32_t>(semantics.nodes.size());
    }

    // Returns the range of tokens that this node will take directly, and
    // is not available to the node's children.
    // Usually empty, but sometimes children cover tokens but shouldn't own them.
    clang::SourceRange early_source_range(const SemanticNode& N) {
        if(const clang::Decl* VD = N.get<clang::VarDecl>()) {
            // We want the name in the var-decl to be taken by the decl itself and
            // not by any children. Ususally, we don't need this, because source
            // ranges of children are not overlapped with their parent's.
            // An exception is lambda captured var decl, where AutoTypeLoc is
            // overlapped with the name loc.
            //    auto fun = [bar = foo]() { ... }
            //                ~~~~~~~~~   VarDecl
            //                ~~~         |- AutoTypeLoc
            return VD->getLocation();
        }

        // When referring to a destructor ~Foo(), attribute Foo to the destructor
        // rather than the TypeLoc nested inside it.
        // We still traverse the TypeLoc, because it may contain other targeted
        // things like the T in ~Foo<T>().
        if(const auto* CDD = N.get<clang::CXXDestructorDecl>()) {
            return CDD->getNameInfo().getNamedTypeInfo()->getTypeLoc().getBeginLoc();
        }

        if(const auto* ME = N.get<clang::MemberExpr>()) {
            auto name_info = ME->getMemberNameInfo();
            if(name_info.getName().getNameKind() == clang::DeclarationName::CXXDestructorName) {
                return name_info.getNamedTypeInfo()->getTypeLoc().getBeginLoc();
            }
        }

        return clang::SourceRange();
    }

    // Take tokens for N, after processing its children.
    // By default this takes all untaken tokens in its source range.
    // We override this if we want to take fewer tokens (e.g. there are gaps).
    void take_tokens_for(const SemanticNode& N, std::uint32_t self) {
        // CXXConstructExpr often shows implicit construction, like `string s;`.
        // Don't associate any tokens with it unless there's some syntax like {}.
        // This prevents it from taking 's', its primary location.
        if(const auto* CCE = N.get<clang::CXXConstructExpr>()) {
            take_range(CCE->getParenOrBraceRange(), self);
            return;
        }

        // ExprWithCleanups is always implicit. It often wraps CXXConstructExpr.
        // Prevent it taking 's' in the case above.
        if(N.get<clang::ExprWithCleanups>()) {
            return;
        }

        // Declarators nest "inside out", with parent types inside child ones.
        // Instead of taking the whole range (clobbering parent tokens), carefully
        // take the tokens owned by this node and non-declarator children.
        // (We could manipulate traversal order instead, but this is easier).
        //
        // Non-declarator types nest normally, and are handled like other nodes.
        //
        // Example:
        //   Vec<R<int>(*[2])(A<char>)> is a Vec of arrays of pointers to functions,
        //                              which accept A<char> and return R<int>.
        // The TypeLoc hierarchy:
        //   Vec<R<int>(*[2])(A<char>)> m;
        //   Vec<#####################>      TemplateSpecialization Vec
        //       --------[2]----------       `-Array
        //       -------*-------------         `-Pointer
        //       ------(----)---------           `-Paren
        //       ------------(#######)             `-Function
        //       R<###>                              |-TemplateSpecialization R
        //         int                               | `-Builtin int
        //                    A<####>                `-TemplateSpecialization A
        //                      char                   `-Builtin char
        //
        // In each row
        //   --- represents untaken parts of the SourceRange.
        //   ### represents parts that children already took.
        if(const auto* TL = N.get<clang::TypeLoc>()) {
            if(auto PTL = TL->getAs<clang::ParenTypeLoc>()) {
                take_range(PTL.getLParenLoc(), self);
                take_range(PTL.getRParenLoc(), self);
                return;
            }

            if(auto ATL = TL->getAs<clang::ArrayTypeLoc>()) {
                take_range(ATL.getBracketsRange(), self);
                return;
            }

            if(auto PTL = TL->getAs<clang::PointerTypeLoc>()) {
                take_range(PTL.getStarLoc(), self);
                return;
            }

            if(auto BTL = TL->getAs<clang::BlockPointerTypeLoc>()) {
                take_range(BTL.getCaretLoc(), self);
                return;
            }

            if(auto FTL = TL->getAs<clang::FunctionTypeLoc>()) {
                take_range(clang::SourceRange(FTL.getLParenLoc(), FTL.getEndLoc()), self);
                return;
            }
        }

        // An implicit cast spans exactly the operator it wraps, as in each
        // link of `a = b = c = ...`.
        if(const auto* expr = N.get<clang::Expr>()) {
            if(const auto* op = llvm::dyn_cast<clang::BinaryOperator>(expr->IgnoreImpCasts())) {
                take_range(operator_range(op), self);
                return;
            }
        }

        take_range(taken_source_range(N), self);
    }

    /// clang bug: clang finds a binary operator's ends by recursing down its
    /// operands, quadratic over a chain like `a + b + c + ...`. The operands
    /// popped first, so a nested operator's range is already known.
    clang::SourceRange operator_range(const clang::BinaryOperator* op) {
        auto known = [&](const clang::Expr* expr) -> std::optional<clang::SourceRange> {
            if(auto it = operator_ranges.find(expr->IgnoreImpCasts());
               it != operator_ranges.end()) {
                return it->second;
            }
            return std::nullopt;
        };
        if(auto range = known(op)) {
            return *range;
        }
        auto lhs = known(op->getLHS());
        auto rhs = known(op->getRHS());
        clang::SourceRange range(lhs ? lhs->getBegin() : op->getLHS()->getBeginLoc(),
                                 rhs ? rhs->getEnd() : op->getRHS()->getEndLoc());
        operator_ranges.try_emplace(op, range);
        return range;
    }

    // Take all untaken expanded tokens in S for node `self`.
    void take_range(clang::SourceRange S, std::uint32_t self) {
        // An instantiation node's range points into the pattern (an explicit
        // class instantiation's still spans the directive) and it carries no
        // references; the written nodes own those tokens.
        if(semantics.nodes[self].flags.in_instantiation) {
            return;
        }

        auto& token_map = unit.focus_file().tokens();
        auto tokens = token_map.expanded(S);
        if(tokens.empty()) {
            take_preamble(S, self);
            return;
        }
        auto begin = static_cast<unsigned>(tokens.data() - token_map.expanded().data());
        auto end = begin + static_cast<unsigned>(tokens.size());
        for(auto index = taken.find_first_unset_in(begin, end); index != -1;
            index = taken.find_first_unset_in(index + 1, end)) {
            taken.set(index);
            if(auto spelled = token_map.origin(index)) {
                add_token_entry(*spelled, self);
            }
        }
    }

    // Take the untaken spelled tokens of S in the preamble a PCH parsed,
    // which the stream never held: a global module fragment's declarations.
    // A macro's argument is taken where it is written, the rest of its
    // expansion at the invocation's name, as TokenMap::origin maps them.
    void take_preamble(clang::SourceRange S, std::uint32_t self) {
        auto focus = unit.focus_file();
        if(!focus.parsed_by_pch(S.getBegin()) || !focus.parsed_by_pch(S.getEnd())) {
            return;
        }
        auto begin = unit.seen_at(S.getBegin());
        auto end = unit.seen_at(S.getEnd());
        auto& token_map = unit.focus_file().tokens();
        auto first = token_map.spelled_at_or_after(begin.offset);
        // A macro can spell its argument before the tokens around it.
        auto last = std::max(first, token_map.spelled_at_or_after(end.offset + 1));
        for(auto index = taken_preamble.find_first_unset_in(first, last); index != -1;
            index = taken_preamble.find_first_unset_in(index + 1, last)) {
            taken_preamble.set(index);
            add_token_entry(index, self);
        }
    }

    // Add an ownership entry for spelled token `index` unless it is one a
    // selection does not count.
    void add_token_entry(std::uint32_t index, std::uint32_t self) {
        if(!should_ignore_token(unit.focus_file().kind(semantics.tokens[index])) &&
           !semantics.pp_ignored[index]) {
            entries.emplace_back(index, self);
        }
    }

    // Add one ownership entry at `offset` regardless of the selection ignore
    // set — preprocessor nodes own their directive tokens — but never for a
    // comment, which a Comment node stands for by its range alone.
    void add_directive_entry(unsigned offset, std::uint32_t self) {
        auto indices = views::iota(0u, static_cast<std::uint32_t>(semantics.tokens.size()));
        auto it = ranges::partition_point(indices, [&](std::uint32_t i) {
            return semantics.tokens[i].range.begin < offset;
        });
        if(it != indices.end() && semantics.tokens[*it].range.begin == offset &&
           semantics.tokens[*it].kind != clang::tok::comment) {
            entries.emplace_back(*it, self);
        }
    }

    // Cross-check the lexically scanned module declarations against the
    // compiled module before they become nodes: valid code cannot spell
    // these token patterns with another meaning, but invalid or disabled
    // code can, and a node must never outrank the compiler.
    void filter_module_declarations() {
        auto& modules = semantics.modules;
        auto* mod = unit.context().getCurrentNamedModule();
        if(!mod) {
            modules.clear();
            return;
        }

        // The declaration form additionally anchors on the compiler's
        // DefinitionLoc — the written `module` keyword of the real
        // declaration. This survives macro-spelled names (the keyword is
        // always written) and kills duplicates in disabled branches.
        auto focus = unit.focus_file();
        std::optional<unsigned> definition_offset;
        if(auto def_loc = mod->DefinitionLoc; def_loc.isValid()) {
            definition_offset = focus.written_offset(def_loc);
        }
        std::optional<unsigned> private_offset;
        if(auto* fragment = mod->getPrivateModuleFragment()) {
            private_offset = focus.written_offset(fragment->DefinitionLoc);
        }

        std::erase_if(modules, [&](const LexicalInfo::ModuleDeclaration& module) {
            switch(module.kind) {
                // The introducer is necessarily the file's first token, so no
                // conditional can disable it.
                case LexicalInfo::ModuleDeclaration::Kind::GlobalFragment: return false;

                // The DefinitionLoc anchor subsumes liveness: a duplicate in
                // a disabled branch sits at a different offset. The private
                // fragment's module is defined at its `private` keyword.
                case LexicalInfo::ModuleDeclaration::Kind::Declaration:
                    return definition_offset != module.keyword.begin;
                case LexicalInfo::ModuleDeclaration::Kind::PrivateFragment:
                    return private_offset != module.partition_parts.front().begin;
            }
            std::unreachable();
        });
    }

    // Append the focus file's preprocessor directives and lexically
    // scanned entities as nodes owning their name tokens. These live outside
    // the AST segment: parent chains do not include them (yet), and selection
    // ignores them, but hover and document links see macros, includes and
    // imports as first-class nodes.
    void append_directives() {
        semantics.modules = unit.focus_file().lexical().modules;
        filter_module_declarations();

        struct Entry {
            unsigned offset;
            SemanticNode node;
            llvm::SmallVector<unsigned, 2> extra_offsets;
        };

        std::vector<Entry> directives;

        auto focus = unit.focus_file();
        /// Where the focus file writes `location` itself, not through a macro.
        auto written_here = [&](clang::SourceLocation location) -> std::optional<std::uint32_t> {
            return location.isFileID() ? focus.written_offset(location) : std::nullopt;
        };
        if(auto it = unit.directives().find(focus_fid); it != unit.directives().end()) {
            auto& directive = it->second;

            for(auto& macro: directive.macros) {
                if(auto offset = written_here(macro.loc)) {
                    directives.push_back({*offset, SemanticNode(&macro), {}});
                }
            }

            for(auto& include: directive.includes) {
                if(auto offset = written_here(include.location)) {
                    directives.push_back({*offset, SemanticNode(&include), {}});
                }
            }

            for(auto& import: directive.imports) {
                /// An import spelled through a macro carries macro locations;
                /// name tokens written as macro arguments still resolve to
                /// spelled focus-file tokens.
                Entry entry{0, SemanticNode(&import), {}};
                std::optional<unsigned> anchor;
                if(auto offset = written_here(import.location)) {
                    anchor = *offset;
                    entry.extra_offsets.push_back(*offset);
                }
                for(auto loc: import.name_locations) {
                    if(auto name_offset = focus.written_offset(loc)) {
                        if(!anchor) {
                            anchor = *name_offset;
                        }
                        entry.extra_offsets.push_back(*name_offset);
                    }
                }
                if(anchor) {
                    entry.offset = *anchor;
                    directives.push_back(std::move(entry));
                }
            }
        }

        // A comment node owns no token; it participates by its payload range
        // only.
        for(auto& comment: unit.comments(focus_fid)) {
            directives.push_back({comment.range.begin, SemanticNode(&comment), {}});
        }

        // A module declaration owns its written tokens: the keywords, the
        // name parts and the partition colon; the separators stay unowned,
        // matching imports.
        for(auto& module: semantics.modules) {
            Entry entry{module.keyword.begin, SemanticNode(&module), {}};
            if(module.export_keyword.valid()) {
                entry.offset = module.export_keyword.begin;
                entry.extra_offsets.push_back(module.export_keyword.begin);
            }
            entry.extra_offsets.push_back(module.keyword.begin);
            for(auto& part: module.name_parts) {
                entry.extra_offsets.push_back(part.begin);
            }
            if(module.colon.valid()) {
                entry.extra_offsets.push_back(module.colon.begin);
            }
            for(auto& part: module.partition_parts) {
                entry.extra_offsets.push_back(part.begin);
            }
            directives.push_back(std::move(entry));
        }

        ranges::sort(directives, {}, &Entry::offset);

        for(auto& entry: directives) {
            auto self = static_cast<std::uint32_t>(semantics.nodes.size());
            semantics.nodes.push_back({entry.node, Semantics::invalid, self + 1});
            add_directive_entry(entry.offset, self);
            for(auto offset: entry.extra_offsets) {
                add_directive_entry(offset, self);
            }
        }
    }

    // Lay the accumulated entries out by token (CSR), each token's owners
    // ascending and distinct, and count per-node ownership.
    void finalize() {
        auto& offsets = semantics.owner_begin;
        auto& owners = semantics.owner_nodes;
        offsets.assign(semantics.tokens.size() + 1, 0);
        for(auto [token, node]: entries) {
            offsets[token + 1] += 1;
        }
        std::partial_sum(offsets.begin(), offsets.end(), offsets.begin());
        owners.resize(entries.size());
        auto next = offsets;
        for(auto [token, node]: entries) {
            owners[next[token]] = node;
            next[token] += 1;
        }

        // A node taking a macro's tokens owns its name once.
        std::uint32_t kept = 0;
        std::uint32_t start = 0;
        for(std::size_t token = 0; token + 1 < offsets.size(); token += 1) {
            auto stop = offsets[token + 1];
            auto bucket = std::span(owners).subspan(start, stop - start);
            ranges::sort(bucket);
            offsets[token] = kept;
            for(auto node: ranges::subrange(bucket.begin(), ranges::unique(bucket).begin())) {
                owners[kept] = node;
                kept += 1;
                semantics.nodes[node].owned += 1;
            }
            start = stop;
        }
        offsets.back() = kept;
        owners.resize(kept);
    }

    Semantics& semantics;
    CompilationUnit& unit;
    SemanticsOptions options;
    clang::FileID focus_fid;

    /// Per expanded token, whether a node took it.
    llvm::BitVector taken;

    /// Per spelled token, whether a node took it from the preamble.
    llvm::BitVector taken_preamble;

    llvm::SmallVector<std::uint32_t, 64> stack;

    /// Depth of enclosing instantiation subtrees; nodes pushed while it is
    /// non-zero are flagged in_instantiation.
    std::uint32_t instantiation_depth = 0;

    /// The instantiation root traverse_instantiations is in, and every
    /// root it traverses.
    const clang::Decl* visiting_root = nullptr;
    llvm::DenseSet<const clang::Decl*> root_set;

    /// The body of the function being traversed whose body and constructor
    /// initializers are left out (SemanticsOptions::every_body).
    const clang::Stmt* skipped_body = nullptr;

    /// The source ranges of the binary operators popped so far.
    llvm::DenseMap<const clang::Expr*, clang::SourceRange> operator_ranges;

    /// (spelled token index, owning node index) pairs, laid out in
    /// finalize().
    std::vector<std::pair<std::uint32_t, std::uint32_t>> entries;
};

// LIMITATION: while a member access is typed (`return copy.`), clang's parser
// drops the whole expression, so the map has no node for the object before
// the dot: it loses its color, hover and navigation on every `.` until the
// member's name is written, as in clangd (clice-io/clice#1057, item 24).
Semantics Semantics::build(CompilationUnit& unit, SemanticsOptions options) {
    Semantics semantics;
    SemanticsBuilder::build(semantics, unit, options);
    return semantics;
}

namespace {

using References = llvm::SmallVector<Reference, 2>;

void refer(References& out,
           const clang::NamedDecl* decl,
           RelationKind kind,
           clang::SourceLocation location) {
    if(decl) {
        out.push_back({decl, kind, location});
    }
}

/// The reference a written name makes, through its last token when it has
/// several.
void refer_name(References& out,
                const clang::NamedDecl* decl,
                RelationKind kind,
                const clang::DeclarationNameInfo& name) {
    if(!decl) {
        return;
    }
    auto range = written_name(name, decl->getASTContext());
    auto end = range.getEnd() == range.getBegin() ? clang::SourceLocation() : range.getEnd();
    out.push_back({decl, kind, range.getBegin(), end});
}

/// References of `kind` to the candidates a dependent name or an overload
/// set may mean. A using shadow stands for its target, and each introducing
/// using-declaration is referenced once: hover picks it when the set is
/// otherwise ambiguous.
void refer_candidates(References& out,
                      auto&& candidates,
                      const clang::DeclarationNameInfo& name,
                      RelationKind kind) {
    llvm::SmallPtrSet<const clang::UsingDecl*, 2> introducers;
    for(const clang::NamedDecl* target: candidates) {
        if(auto* shadow = llvm::dyn_cast<clang::UsingShadowDecl>(target)) {
            if(auto* UD = llvm::dyn_cast<clang::UsingDecl>(shadow->getIntroducer())) {
                introducers.insert(UD);
            }
        }
        refer_name(out, target->getUnderlyingDecl(), kind, name);
    }
    for(const auto* UD: introducers) {
        refer_name(out, UD, kind, name);
    }
}

/// A reference at `location`, the token standing for the conversion, to the
/// conversion function `expr` calls when it converts (an `if consteval` has
/// no condition).
void refer_conversion(References& out, const clang::Expr* expr, clang::SourceLocation location) {
    if(!expr) {
        return;
    }
    expr = expr->IgnoreParens();
    if(auto* EWC = llvm::dyn_cast<clang::ExprWithCleanups>(expr)) {
        expr = EWC->getSubExpr()->IgnoreParens();
    }
    if(auto* cast = llvm::dyn_cast<clang::CastExpr>(expr)) {
        refer(out,
              llvm::dyn_cast_if_present<clang::CXXConversionDecl>(cast->getConversionFunction()),
              RelationKind::Reference,
              location);
    }
}

/// References at `location` to the functions a generated statement tree
/// calls by the names the language fixes (`begin`, `await_ready`,
/// `return_value`).
void refer_calls_named(References& out,
                       const clang::Stmt* S,
                       llvm::ArrayRef<llvm::StringRef> names,
                       clang::SourceLocation location) {
    if(!S) {
        return;
    }
    if(auto* call = llvm::dyn_cast<clang::CallExpr>(S)) {
        auto* callee = call->getDirectCallee();
        if(auto* name = callee ? callee->getIdentifier() : nullptr;
           name && ranges::contains(names, name->getName())) {
            refer(out, callee, RelationKind::Reference, location);
            return;
        }
    }
    for(auto* child: S->children()) {
        refer_calls_named(out, child, names, location);
    }
}

/// References of `kind` to `method` at the pieces of its selector written at
/// `pieces`: the first is the use, the others its later pieces. A piece with
/// no name (the second `:` of `add:(int)a :(int)b`) spells nothing.
void refer_selector(References& out,
                    const clang::ObjCMethodDecl* method,
                    RelationKind kind,
                    llvm::ArrayRef<clang::SourceLocation> pieces) {
    if(!method) {
        return;
    }
    auto selector = method->getSelector();
    bool later = false;
    for(auto [index, piece]: views::enumerate(pieces)) {
        if(selector.getNameForSlot(static_cast<unsigned>(index)).empty()) {
            continue;
        }
        out.push_back({.decl = method, .kind = kind, .location = piece, .later_piece = later});
        later = true;
    }
}

/// References to the Objective-C method a message or a `@selector` names. An
/// accessor a property synthesizes stands for its class's declaration of it,
/// itself when the class has none. An accessor clang declares for a property
/// is written nowhere, and the name names the property, at its first piece;
/// a `@selector` a macro writes has none to place it at.
void refer_method(References& out,
                  const clang::ObjCMethodDecl* method,
                  RelationKind kind,
                  llvm::ArrayRef<clang::SourceLocation> pieces) {
    if(!method) {
        return;
    }
    if(method->isSynthesizedAccessorStub()) {
        method = method->getCanonicalDecl();
    }
    if(method->isImplicit() && !method->isSynthesizedAccessorStub()) {
        if(!pieces.empty()) {
            refer(out, method->findPropertyDecl(), kind, pieces.front());
        }
        return;
    }
    refer_selector(out, method, kind, pieces);
}

/// References to the protocols a declaration or a type lists, at their names.
void refer_protocols(References& out, auto&& protocols, auto&& locations) {
    for(auto [protocol, location]: views::zip(protocols, locations)) {
        refer(out, protocol, RelationKind::Reference, location);
    }
}

void decl_references(const clang::Decl* D, References& out, types::TemplateResolver* resolver) {
    /// @interface Shape : NSObject <Drawable>   @class Shape;
    ///            ^~~~ declaration   ^~~~ reference to each protocol, and
    /// to the class from a forward declaration, which tells a reader nothing
    /// of it and which headers repeat by the hundred: a class of the SDK,
    /// which no @implementation defines, is declared by its @interface
    /// alone. The @implementation defines the class.
    if(auto* ID = llvm::dyn_cast<clang::ObjCInterfaceDecl>(D)) {
        bool declares = ID->isThisDeclarationADefinition();
        refer(out,
              ID,
              declares ? RelationKind::Declaration : RelationKind::Reference,
              ID->getLocation());
        if(declares) {
            refer_protocols(out, ID->protocols(), ID->protocol_locs());
        }
        return;
    }

    /// @implementation Shape
    ///                 ^~~~ definition of the class
    if(auto* IMD = llvm::dyn_cast<clang::ObjCImplementationDecl>(D)) {
        refer(out, IMD, RelationKind::Definition, IMD->getLocation());
        refer(out,
              decls::objc_class_name(IMD->getSuperClass(), IMD->getSuperClassLoc()),
              RelationKind::Reference,
              IMD->getSuperClassLoc());
        return;
    }

    /// @interface Shape (Extras) <Drawable>   @interface Shape ()
    ///            ^~~~ reference  ^~~~ declaration of the category; an
    /// extension, which has no name, is declared at its `(`
    if(auto* CD = llvm::dyn_cast<clang::ObjCCategoryDecl>(D)) {
        refer(out,
              decls::objc_class_name(CD->getClassInterface(), CD->getLocation()),
              RelationKind::Reference,
              CD->getLocation());
        if(auto name =
               CD->IsClassExtension() ? decls::objc_extension_paren(*CD) : CD->getCategoryNameLoc();
           name.isValid()) {
            refer(out, CD, RelationKind::Declaration, name);
        }
        refer_protocols(out, CD->protocols(), CD->protocol_locs());
        return;
    }

    /// @implementation Shape (Extras)
    ///                 ^~~~ reference  ^~~~ definition of the category
    if(auto* CID = llvm::dyn_cast<clang::ObjCCategoryImplDecl>(D)) {
        refer(out,
              decls::objc_class_name(CID->getClassInterface(), CID->getLocation()),
              RelationKind::Reference,
              CID->getLocation());
        refer(out, CID, RelationKind::Definition, CID->getCategoryNameLoc());
        return;
    }

    /// @protocol Drawable <NSObject>   @protocol Drawable;
    ///           ^~~~ definition        ^~~~ reference, as a class's
    ///                                  forward declaration is
    if(auto* PD = llvm::dyn_cast<clang::ObjCProtocolDecl>(D)) {
        bool defines = PD->isThisDeclarationADefinition();
        refer(out,
              PD,
              defines ? RelationKind::Definition : RelationKind::Reference,
              PD->getLocation());
        if(defines) {
            refer_protocols(out, PD->protocols(), PD->protocol_locs());
        }
        return;
    }

    /// - (void)setX:(double)x y:(double)y;
    ///         ^~~~           ^~~~ declaration (definition with a body)
    if(auto* MD = llvm::dyn_cast<clang::ObjCMethodDecl>(D)) {
        llvm::SmallVector<clang::SourceLocation, 4> pieces;
        MD->getSelectorLocs(pieces);
        refer_selector(out,
                       MD,
                       MD->isThisDeclarationADefinition() ? RelationKind::Definition
                                                          : RelationKind::Declaration,
                       pieces);
        return;
    }

    /// @property (nonatomic) double x;
    ///                              ^~~~ declaration
    if(auto* PD = llvm::dyn_cast<clang::ObjCPropertyDecl>(D)) {
        refer(out, PD, RelationKind::Declaration, PD->getLocation());
        return;
    }

    /// @synthesize name = _name;
    ///             ^~~~   ^~~~~ the instance variable: a definition of one
    ///             |            it synthesizes, a reference to one declared
    ///             reference to the property
    /// `@synthesize name;` binds the instance variable `name`, a reference
    /// at the property's when the class declares it. What a property
    /// synthesizes with no @synthesize written is nowhere.
    if(auto* PID = llvm::dyn_cast<clang::ObjCPropertyImplDecl>(D)) {
        if(PID->getBeginLoc().isInvalid()) {
            return;
        }
        refer(out, PID->getPropertyDecl(), RelationKind::Reference, PID->getLocation());
        const auto* ivar = PID->getPropertyIvarDecl();
        auto location = PID->getPropertyIvarDeclLoc();
        if(ivar && location.isValid() &&
           (location != PID->getLocation() || !ivar->getSynthesize())) {
            refer(out,
                  ivar,
                  ivar->getSynthesize() ? RelationKind::Definition : RelationKind::Reference,
                  location);
        }
        return;
    }

    /// @compatibility_alias Quill Pen;
    ///                      ^~~~~ ^~~ reference to the class
    ///                      declaration
    if(auto* CAD = llvm::dyn_cast<clang::ObjCCompatibleAliasDecl>(D)) {
        auto [alias, name] = decls::objc_alias_names(*CAD);
        if(name.isValid()) {
            refer(out, CAD, RelationKind::Declaration, alias);
            refer(out,
                  decls::objc_class_name(CAD->getClassInterface(), name),
                  RelationKind::Reference,
                  name);
        }
        return;
    }

    /// namespace Foo = Bar
    ///            ^     ^~~~ reference
    ///            ^~~~ definition
    if(auto* NAD = llvm::dyn_cast<clang::NamespaceAliasDecl>(D)) {
        refer(out, NAD, RelationKind::Definition, NAD->getLocation());
        if(auto* target = NAD->getAliasedNamespace()) {
            refer(out, target, RelationKind::Reference, NAD->getTargetNameLoc());
        } else if(auto* splice = NAD->getSpliceOperand(); splice && resolver) {
            refer(out,
                  resolver->reflected_decl(splice),
                  RelationKind::Guess,
                  splice->getBeginLoc());
        }
        return;
    }

    /// namespace Foo { }
    ///            ^~~~ definition
    if(auto* ND = llvm::dyn_cast<clang::NamespaceDecl>(D)) {
        refer(out, ND, RelationKind::Definition, ND->getLocation());
        return;
    }

    /// using namespace Foo
    ///                  ^~~~~~~ reference
    if(auto* UDD = llvm::dyn_cast<clang::UsingDirectiveDecl>(D)) {
        /// As-written: `using namespace Alias` references the alias, not the
        /// underlying namespace.
        refer(out,
              UDD->getNominatedNamespaceAsWritten(),
              RelationKind::Reference,
              UDD->getLocation());
        return;
    }

    /// label:
    ///   ^~~~ definition
    if(auto* LD = llvm::dyn_cast<clang::LabelDecl>(D)) {
        refer(out, LD, RelationKind::Definition, LD->getLocation());
        return;
    }

    /// struct X { int foo; };
    ///                 ^~~~ definition
    if(auto* FD = llvm::dyn_cast<clang::FieldDecl>(D)) {
        refer(out, FD, RelationKind::Definition, FD->getLocation());
        return;
    }

    /// __declspec(property(get = get_value)) int value;
    ///                                            ^~~~ definition
    if(auto* MSPD = llvm::dyn_cast<clang::MSPropertyDecl>(D)) {
        refer(out, MSPD, RelationKind::Definition, MSPD->getLocation());
        return;
    }

    /// enum Foo { bar };
    ///             ^~~~ definition
    if(auto* ECD = llvm::dyn_cast<clang::EnumConstantDecl>(D)) {
        refer(out, ECD, RelationKind::Definition, ECD->getLocation());
        return;
    }

    /// using Base<T>::foo; — the dependent variant of a using declaration.
    if(auto* UUV = llvm::dyn_cast<clang::UnresolvedUsingValueDecl>(D)) {
        if(resolver) {
            for(auto* target: resolver->lookup(UUV)) {
                refer(out, target, RelationKind::Guess, UUV->getLocation());
            }
        }
        return;
    }

    if(auto* UUT = llvm::dyn_cast<clang::UnresolvedUsingTypenameDecl>(D)) {
        if(resolver) {
            for(auto* target: resolver->lookup(UUT)) {
                refer(out, target, RelationKind::Guess, UUT->getLocation());
            }
        }
        return;
    }

    /// using Foo::bar;
    ///             ^~~~ reference
    /// Shadows are synthetic; reference their underlying targets so hover
    /// and the index see the real declarations. `using Base::Base` names
    /// no copy or move constructor of the base: none is ever inherited.
    if(auto* UD = llvm::dyn_cast<clang::UsingDecl>(D)) {
        for(auto* shadow: UD->shadows()) {
            auto* constructor = llvm::dyn_cast_if_present<clang::CXXConstructorDecl>(
                shadow->getTargetDecl()->getAsFunction());
            if(constructor && constructor->isCopyOrMoveConstructor()) {
                continue;
            }
            refer_name(out, shadow->getTargetDecl(), RelationKind::Candidate, UD->getNameInfo());
        }
        return;
    }

    /// auto [a, b] = std::make_tuple(1, 2);
    ///       ^~~~ definition
    if(auto* BD = llvm::dyn_cast<clang::BindingDecl>(D)) {
        refer(out, BD, RelationKind::Definition, BD->getLocation());
        return;
    }

    /// template <typename T> / template <int N>
    ///                    ^~~~ definition
    /// An unnamed one (`template <class>`) is located at the next token.
    if(llvm::isa<clang::TemplateTypeParmDecl,
                 clang::TemplateTemplateParmDecl,
                 clang::NonTypeTemplateParmDecl>(D)) {
        auto* ND = llvm::cast<clang::NamedDecl>(D);
        if(ND->getDeclName()) {
            refer(out, ND, RelationKind::Definition, ND->getLocation());
        }
        return;
    }

    /// template <typename T> concept Foo = ...;
    ///                                ^~~~ definition
    if(auto* CD = llvm::dyn_cast<clang::ConceptDecl>(D)) {
        refer(out, CD, RelationKind::Definition, CD->getLocation());
        return;
    }

    /// The template decl itself produces no occurrence; the templated decl
    /// inside it does.
    if(llvm::isa<clang::ClassTemplateDecl, clang::FunctionTemplateDecl, clang::VarTemplateDecl>(
           D)) {
        return;
    }

    /// template void foo<int>(int);
    ///               ^~~~ reference
    /// RecursiveASTVisitor visits the directive's qualifier, declared type
    /// and template arguments, never the entity's name.
    if(auto* EID = llvm::dyn_cast<clang::ExplicitInstantiationDecl>(D)) {
        refer(out, EID->getSpecialization(), RelationKind::Reference, EID->getNameLoc());
        return;
    }

    /// struct/class/union/enum Foo { ... };
    ///                          ^~~~ declaration/definition
    if(auto* TD = llvm::dyn_cast<clang::TagDecl>(D)) {
        if(auto* CTSD = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(TD)) {
            switch(CTSD->getSpecializationKind()) {
                /// The semantic map records instantiations, implicit and
                /// explicit alike; nothing of them is written here.
                case clang::TSK_Undeclared:
                case clang::TSK_ImplicitInstantiation:
                case clang::TSK_ExplicitInstantiationDeclaration:
                case clang::TSK_ExplicitInstantiationDefinition: {
                    return;
                }

                case clang::TSK_ExplicitSpecialization: {
                    break;
                }
            }
        }

        /// template <typename T> friend class Foo;
        ///                                     ^~~~ reference: a friend
        /// declaration only grants access, code names the class through its
        /// own declarations
        const clang::Decl* declared = TD;
        if(const auto* described = TD->getDescribedTemplate()) {
            declared = described;
        }
        RelationKind kind = declared->getFriendObjectKind() != clang::Decl::FOK_None
                                ? RelationKind::Reference
                            : TD->isThisDeclarationADefinition() ? RelationKind::Definition
                                                                 : RelationKind::Declaration;
        refer(out, TD, kind, TD->getLocation());
        return;
    }

    /// void foo() { ... }
    ///       ^~~~ declaration/definition
    if(auto* FD = llvm::dyn_cast<clang::FunctionDecl>(D)) {
        switch(FD->getTemplateSpecializationKind()) {
            case clang::TSK_ImplicitInstantiation:
            case clang::TSK_ExplicitInstantiationDeclaration:
            case clang::TSK_ExplicitInstantiationDefinition: {
                return;
            }

            case clang::TSK_Undeclared:
            case clang::TSK_ExplicitSpecialization: {
                break;
            }
        }

        RelationKind kind = FD->isThisDeclarationADefinition() ? RelationKind::Definition
                                                               : RelationKind::Declaration;
        refer_name(out, FD, kind, FD->getNameInfo());

        /// void draw() override;
        ///             ^~~~ leads to the methods it overrides, as `final` does;
        /// an out-of-line definition inherits the attribute, not the token
        if(auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(FD)) {
            for(auto* attr: method->attrs()) {
                if(llvm::isa<clang::OverrideAttr, clang::FinalAttr>(attr) && !attr->isInherited()) {
                    for(auto* overridden: method->overridden_methods()) {
                        refer(out, overridden, RelationKind::Implied, attr->getLocation());
                    }
                }
            }
        }
        return;
    }

    /// using Foo = int;
    ///        ^~~~ definition
    if(auto* TND = llvm::dyn_cast<clang::TypedefNameDecl>(D)) {
        refer(out, TND, RelationKind::Definition, TND->getLocation());
        return;
    }

    /// int foo = 2;
    ///      ^~~~ declaration/definition
    if(auto* VD = llvm::dyn_cast<clang::VarDecl>(D)) {
        if(auto* VTSD = llvm::dyn_cast<clang::VarTemplateSpecializationDecl>(VD)) {
            switch(VTSD->getSpecializationKind()) {
                case clang::TSK_ImplicitInstantiation:
                case clang::TSK_ExplicitInstantiationDeclaration:
                case clang::TSK_ExplicitInstantiationDefinition: {
                    return;
                }

                case clang::TSK_Undeclared:
                case clang::TSK_ExplicitSpecialization: {
                    break;
                }
            }
        }

        /// An unnamed parameter is located at the next token; a structured
        /// binding's holder at its `[`, the bindings spell the names.
        if(VD->getDeclName() ||
           (llvm::isa<clang::DecompositionDecl>(VD) && VD->getDeclContext()->isFileContext() &&
            VD->getASTContext().getLangOpts().Reflection)) {
            RelationKind kind = VD->isThisDeclarationADefinition() ? RelationKind::Definition
                                                                   : RelationKind::Declaration;
            refer(out, VD, kind, VD->getLocation());
        }

        /// Widget b = a; / [x = std::move(w)]
        ///          ^~~~ reference to the declared constructor the copy
        /// initialization runs, when nothing else spells it
        if(auto* init = VD->getInit(); init && VD->getInitStyle() == clang::VarDecl::CInit) {
            auto* construct = llvm::dyn_cast<clang::CXXConstructExpr>(init->IgnoreImplicit());
            if(construct && construct->getParenOrBraceRange().isInvalid() &&
               construct->getBeginLoc().isFileID()) {
                auto& context = VD->getASTContext();
                auto equal = clang::Lexer::findPreviousToken(construct->getBeginLoc(),
                                                             context.getSourceManager(),
                                                             context.getLangOpts(),
                                                             false);
                if(auto* constructor = decls::constructor_of(construct);
                   equal && equal->is(clang::tok::equal) && !constructor->isImplicit()) {
                    refer(out, constructor, RelationKind::Reference, equal->getLocation());
                }
            }
        }
        return;
    }
}

const clang::NamedDecl* template_target(const clang::TemplateDecl* decl) {
    if(auto* pattern = decl->getTemplatedDecl()) {
        return pattern;
    }
    return decl;
}

void type_loc_references(clang::TypeLoc TL, References& out, types::TemplateResolver* resolver) {
    if(auto splice = TL.getAs<clang::TypeOfExprTypeLoc>();
       splice && splice.getTypePtr()->getKind() == clang::TypeOfKind::Splice) {
        auto type = splice.getTypePtr()->getSplicedType();
        if(type.isNull()) {
            if(resolver) {
                auto resolved = resolver->resolve(TL.getType());
                refer(out,
                      types::decl_of(resolved, resolver),
                      RelationKind::Guess,
                      splice.getLParenLoc());
            }
            return;
        }
        const clang::NamedDecl* target = nullptr;
        if(auto* deduced = llvm::dyn_cast<clang::DeducedTemplateSpecializationType>(type)) {
            if(auto* templ = deduced->getTemplateName().getAsTemplateDecl()) {
                target = template_target(templ);
            }
        } else {
            target = types::decl_of(type, resolver);
        }
        refer(out, target, RelationKind::Reference, splice.getLParenLoc());
        return;
    }
    /// Shape *shape;  NSArray<id<Drawable>> *shapes;
    /// ^~~~ reference          ^~~~ reference to each protocol
    /// a reference to the compatibility alias the name may write instead
    if(auto OITL = TL.getAs<clang::ObjCInterfaceTypeLoc>()) {
        refer(out,
              decls::objc_class_name(OITL.getIFaceDecl(), OITL.getNameLoc()),
              RelationKind::Reference,
              OITL.getNameLoc());
        return;
    }
    if(auto OOTL = TL.getAs<clang::ObjCObjectTypeLoc>()) {
        /// `id<Drawable>` and `Class<Drawable>` spell the typedef a bare
        /// `id` or `Class` names.
        if(OOTL.getNumProtocols() != 0) {
            auto& context = OOTL.getProtocol(0)->getASTContext();
            const auto* type = OOTL.getTypePtr();
            const clang::NamedDecl* base = type->isObjCQualifiedId() ? context.getObjCIdDecl()
                                           : type->isObjCQualifiedClass()
                                               ? context.getObjCClassDecl()
                                               : nullptr;
            refer(out, base, RelationKind::Reference, OOTL.getBaseLoc().getBeginLoc());
        }
        refer_protocols(out, OOTL.getTypePtr()->getProtocols(), OOTL.getProtocolLocs());
        return;
    }
    /// @interface Box<ObjectType> - (ObjectType)first;
    ///                                ^~~~ reference
    if(auto OTPTL = TL.getAs<clang::ObjCTypeParamTypeLoc>()) {
        refer(out, OTPTL.getDecl(), RelationKind::Reference, OTPTL.getNameLoc());
        refer_protocols(out, OTPTL.getTypePtr()->getProtocols(), OTPTL.getProtocolLocs());
        return;
    }

    /// struct Foo foo;
    ///         ^~~~ reference
    if(auto TTL = TL.getAs<clang::TagTypeLoc>()) {
        refer(out, TTL.getDecl(), RelationKind::Reference, TTL.getNameLoc());
        return;
    }

    /// using Foo = int; Foo foo;
    ///                   ^~~~ reference
    if(auto TTL = TL.getAs<clang::TypedefTypeLoc>()) {
        refer(out, TTL.getDecl(), RelationKind::Reference, TTL.getNameLoc());
        return;
    }

    /// template <typename T> void foo(T t)
    ///                                ^~~~ reference
    /// An abbreviated template's `auto` names no parameter the code declares.
    if(auto TTPL = TL.getAs<clang::TemplateTypeParmTypeLoc>()) {
        if(auto* param = TTPL.getDecl(); param && !param->isImplicit()) {
            refer(out, param, RelationKind::Reference, TTPL.getNameLoc());
        }
        return;
    }

    /// std::vector<int>
    ///        ^~~~ reference
    /// X *next; inside the definition of template<class T> struct X — the
    /// written X is the injected class name.
    if(auto ICNTL = TL.getAs<clang::InjectedClassNameTypeLoc>()) {
        refer(out, ICNTL.getDecl(), RelationKind::Reference, ICNTL.getNameLoc());
        return;
    }

    /// using typename B<T>::type; type x; — the dependent variant keeps the
    /// unresolved-using declaration itself, resolved further when possible.
    if(auto UUTL = TL.getAs<clang::UnresolvedUsingTypeLoc>()) {
        for(const auto* target: types::decls_of(UUTL.getType(), resolver)) {
            refer(out, target, RelationKind::Guess, UUTL.getNameLoc());
        }
        return;
    }

    /// using B::value_type; value_type x; — the written type resolves
    /// through the using shadow to the imported type.
    if(auto UTL = TL.getAs<clang::UsingTypeLoc>()) {
        refer(out,
              UTL.getTypePtr()->getDecl()->getTargetDecl(),
              RelationKind::Reference,
              UTL.getNameLoc());
        return;
    }

    /// Box b(1); with CTAD — the written name is a deduced placeholder;
    /// reference the class template's pattern.
    if(auto DTSTL = TL.getAs<clang::DeducedTemplateSpecializationTypeLoc>()) {
        if(auto* TD = DTSTL.getTypePtr()->getTemplateName().getAsTemplateDecl()) {
            refer(out, template_target(TD), RelationKind::Reference, DTSTL.getTemplateNameLoc());
        }
        return;
    }

    if(auto TSTL = TL.getAs<clang::TemplateSpecializationTypeLoc>()) {
        auto* TST = TSTL.getTypePtr();
        if(TST->isDependentType()) {
            /// The arguments are dependent but the template itself is known;
            /// reference its pattern.
            if(auto* TD = TST->getTemplateName().getAsTemplateDecl()) {
                refer(out, template_target(TD), RelationKind::Reference, TSTL.getTemplateNameLoc());
                return;
            }

            /// std::allocator<T>::rebind<U> — the template itself is a
            /// dependent name; a guess, resolved on the primary
            /// template.
            for(const auto* target: types::decls_of(TSTL.getType(), resolver)) {
                refer(out, target, RelationKind::Guess, TSTL.getTemplateNameLoc());
            }
            return;
        }

        /// Prefer the (implicit) specialization over its pattern: hover
        /// renders the concrete type, and the index normalizes back to the
        /// pattern anyway. Alias templates keep the alias itself.
        const clang::NamedDecl* decl = nullptr;
        if(llvm::isa_and_nonnull<clang::ClassTemplateDecl>(
               TST->getTemplateName().getAsTemplateDecl())) {
            decl = TST->getAsCXXRecordDecl();
        }
        if(!decl) {
            decl = types::decl_of(TSTL.getType());
        }

        refer(out, decl, RelationKind::Reference, TSTL.getTemplateNameLoc());
        return;
    }

    /// std::vector<T>::value_type
    ///                      ^~~~ guess, resolved on the primary template
    if(auto DNTL = TL.getAs<clang::DependentNameTypeLoc>()) {
        for(const auto* target: types::decls_of(DNTL.getType(), resolver)) {
            refer(out, target, RelationKind::Guess, DNTL.getNameLoc());
        }
        return;
    }
}

void nns_references(clang::NestedNameSpecifierLoc NNSL, References& out) {
    auto NNS = NNSL.getNestedNameSpecifier();
    switch(NNS.getKind()) {
        /// A namespace or namespace alias; the alias decl itself is
        /// referenced, not the namespace it names.
        case clang::NestedNameSpecifier::Kind::Namespace: {
            refer(out,
                  NNS.getAsNamespaceAndPrefix().Namespace,
                  RelationKind::Reference,
                  NNSL.getLocalBeginLoc());
            break;
        }

        case clang::NestedNameSpecifier::Kind::MicrosoftSuper: {
            /// __super::member (MS extension) — the qualifier names the base
            /// record.
            refer(out, NNS.getAsMicrosoftSuper(), RelationKind::Reference, NNSL.getLocalBeginLoc());
            break;
        }

        /// Type components (including dependent chains, which are
        /// DependentNameTypes) are visited as TypeLocs.
        case clang::NestedNameSpecifier::Kind::Null:
        case clang::NestedNameSpecifier::Kind::Type:
        case clang::NestedNameSpecifier::Kind::Global: {
            break;
        };
    }
}

/// Where a written type's name is: the class, alias or template it refers
/// to there; invalid for a type no declaration's name writes (a builtin, a
/// template parameter an instantiation substituted).
clang::SourceLocation name_location(const clang::TypeSourceInfo& written) {
    References names;
    type_loc_references(written.getTypeLoc().getUnqualifiedLoc(), names, nullptr);
    return names.empty() ? clang::SourceLocation() : names.front().location;
}

/// The class a construction a template leaves open constructs: the one its
/// type names, or the pattern of the class template a dependent
/// specialization names (`Box<T>`) or a deduction from dependent arguments
/// deduces from (`Box(t, t)`), through an alias template to the one it
/// names.
const clang::CXXRecordDecl* constructed_class(clang::QualType type) {
    if(const auto* record = type->getAsCXXRecordDecl()) {
        return record->getDefinition();
    }
    const clang::TemplateDecl* written = nullptr;
    if(const auto* specialization = type->getAs<clang::TemplateSpecializationType>()) {
        written = specialization->getTemplateName().getAsTemplateDecl();
    } else if(const auto* deduced = type->getAs<clang::DeducedTemplateSpecializationType>()) {
        written = deduced->getTemplateName().getAsTemplateDecl();
    }
    if(const auto* alias = llvm::dyn_cast_if_present<clang::TypeAliasTemplateDecl>(written)) {
        return constructed_class(alias->getTemplatedDecl()->getUnderlyingType());
    }
    if(const auto* pattern = llvm::dyn_cast_if_present<clang::ClassTemplateDecl>(written)) {
        return pattern->getTemplatedDecl()->getDefinition();
    }
    return nullptr;
}

/// Whether the constructor's first parameter is a `std::initializer_list`
/// the others leave alone: it takes a braced list of any length.
bool takes_list(const clang::CXXConstructorDecl& constructor) {
    if(constructor.getNumParams() == 0 || constructor.getMinRequiredArguments() > 1) {
        return false;
    }
    const auto* list = types::decl_of(constructor.getParamDecl(0)->getType().getNonReferenceType());
    return list && list->getIdentifier() && list->getIdentifier()->isStr("initializer_list") &&
           list->isInStdNamespace();
}

/// The arguments a construction a template leaves open lists, `(a, b)` or
/// `{a, b}`, and where the list opens.
struct Arguments {
    llvm::ArrayRef<const clang::Expr*> list;

    clang::SourceLocation open;

    bool braced = false;

    /// Whether the constructor takes as many: a pack expansion among them
    /// stands for any number of its own, as a parameter pack takes any
    /// number.
    bool taken_by(const clang::CXXConstructorDecl& constructor) const {
        if(braced && takes_list(constructor)) {
            return true;
        }
        auto packs = static_cast<unsigned>(ranges::count_if(list, [](const clang::Expr* argument) {
            return llvm::isa<clang::PackExpansionExpr>(argument);
        }));
        auto fixed = static_cast<unsigned>(list.size()) - packs;
        auto unbounded = constructor.isVariadic() ||
                         ranges::any_of(constructor.parameters(), [](const clang::ParmVarDecl* p) {
                             return p->isParameterPack();
                         });
        return (packs != 0 || constructor.getMinRequiredArguments() <= fixed) &&
               (fixed <= constructor.getNumParams() || unbounded);
    }
};

std::optional<Arguments> listed_arguments(const clang::Expr* arguments) {
    if(const auto* list = llvm::dyn_cast_if_present<clang::ParenListExpr>(arguments)) {
        return Arguments{.list = list->exprs(), .open = list->getLParenLoc()};
    }
    if(const auto* list = llvm::dyn_cast_if_present<clang::InitListExpr>(arguments)) {
        return Arguments{.list = list->inits(), .open = list->getLBraceLoc(), .braced = true};
    }
    return std::nullopt;
}

/// A construction written with a type's name — `Widget(1)`, `Widget{1}`,
/// `new Widget(1)`, the `Base` of `: Base(1)`: the type, and the
/// construction clang resolves or, inside a template that leaves it open,
/// the arguments it lists.
struct Construction {
    const clang::TypeSourceInfo* type;

    const clang::CXXConstructExpr* construct = nullptr;

    std::optional<Arguments> arguments;
};

std::optional<Construction> construction_of(const SemanticNode& node) {
    auto constructs = [](const clang::Expr* init) {
        return llvm::dyn_cast<clang::CXXConstructExpr>(init->IgnoreImplicit());
    };
    if(const auto* init = node.get<clang::CXXCtorInitializer>()) {
        if(!init->isBaseInitializer() && !init->isDelegatingInitializer()) {
            return std::nullopt;
        }
        return Construction{.type = init->getTypeSourceInfo(),
                            .construct = constructs(init->getInit()),
                            .arguments = listed_arguments(init->getInit())};
    }
    const auto* S = node.get<clang::Stmt>();
    if(const auto* TOE = llvm::dyn_cast_if_present<clang::CXXTemporaryObjectExpr>(S)) {
        return Construction{.type = TOE->getTypeSourceInfo(), .construct = TOE};
    }
    if(const auto* FCE = llvm::dyn_cast_if_present<clang::CXXFunctionalCastExpr>(S);
       FCE && FCE->getCastKind() == clang::CK_ConstructorConversion) {
        return Construction{.type = FCE->getTypeInfoAsWritten(),
                            .construct = constructs(FCE->getSubExpr())};
    }
    if(const auto* NE = llvm::dyn_cast_if_present<clang::CXXNewExpr>(S); NE && !NE->isArray()) {
        // `new Box<T>` default-initializes: it lists no arguments.
        return Construction{.type = NE->getAllocatedTypeSourceInfo(),
                            .construct = NE->getConstructExpr(),
                            .arguments = NE->hasInitializer()
                                             ? listed_arguments(NE->getInitializer())
                                             : Arguments{}};
    }
    if(const auto* UCE = llvm::dyn_cast_if_present<clang::CXXUnresolvedConstructExpr>(S)) {
        return Construction{
            .type = UCE->getTypeSourceInfo(),
            .arguments = UCE->isListInitialization()
                             ? listed_arguments(UCE->getArg(0))
                             : Arguments{.list = llvm::ArrayRef(UCE->arg_begin(), UCE->arg_end()),
                                         .open = UCE->getLParenLoc()}
        };
    }
    return std::nullopt;
}

/// The constructors a type's name calls where it writes a construction: a
/// reference at the name to the one clang resolves; inside a template,
/// which leaves the choice to instantiation, a guess at every constructor
/// of the class, its own or one it inherits, taking that many arguments,
/// which the parenthesis leads to. None where no written constructor runs (an implicit or aggregate
/// construction) or no declaration's name writes the type.
References named_calls(const SemanticNode& node) {
    References out;
    auto construction = construction_of(node);
    auto name = construction ? name_location(*construction->type) : clang::SourceLocation();
    if(name.isInvalid()) {
        return out;
    }
    if(construction->construct) {
        if(const auto* constructor = decls::constructor_of(construction->construct);
           !constructor->isImplicit()) {
            refer(out, constructor, RelationKind::Reference, name);
        }
        return out;
    }
    const auto* record = constructed_class(construction->type->getType());
    // An aggregate's braces initialize its members, calling no constructor.
    if(!construction->arguments || !record ||
       (construction->arguments->braced && record->isAggregate())) {
        return out;
    }
    for(const auto* member: record->decls()) {
        const auto* inherited = llvm::dyn_cast<clang::ConstructorUsingShadowDecl>(member);
        const auto* constructor = llvm::dyn_cast_if_present<clang::CXXConstructorDecl>(
            (inherited ? inherited->getTargetDecl() : member)->getAsFunction());
        // No copy or move constructor of a base is ever inherited.
        if(constructor && !constructor->isImplicit() &&
           !(inherited && constructor->isCopyOrMoveConstructor()) &&
           construction->arguments->taken_by(*constructor)) {
            refer(out, constructor, RelationKind::Guess, name);
            refer(out, constructor, RelationKind::Implied, construction->arguments->open);
        }
    }
    return out;
}

auto splice_target(const clang::Expr* result) -> const clang::NamedDecl* {
    if(!result) {
        return nullptr;
    }
    switch(result->getStmtClass()) {
        case clang::Stmt::ImplicitCastExprClass:
            return splice_target(llvm::cast<clang::ImplicitCastExpr>(result)->getSubExpr());
        case clang::Stmt::ParenExprClass:
            return splice_target(llvm::cast<clang::ParenExpr>(result)->getSubExpr());
        case clang::Stmt::UnaryOperatorClass: {
            auto* op = llvm::cast<clang::UnaryOperator>(result);
            return op->getOpcode() == clang::UO_AddrOf ? splice_target(op->getSubExpr()) : nullptr;
        }
        case clang::Stmt::DeclRefExprClass:
            return llvm::cast<clang::DeclRefExpr>(result)->getDecl();
        case clang::Stmt::ConstantExprClass: break;
        default: return nullptr;
    }
    auto value = llvm::cast<clang::ConstantExpr>(result)->getAPValueResult();
    if(value.isMemberPointer()) {
        return value.getMemberPointerDecl();
    }
    if(!value.isLValue()) {
        return nullptr;
    }
    auto* base = value.getLValueBase().dyn_cast<const clang::ValueDecl*>();
    if(!base || !value.hasLValuePath()) {
        return nullptr;
    }
    const clang::NamedDecl* target = base;
    auto type = base->getType();
    for(auto entry: value.getLValuePath()) {
        if(auto* array = type->getAsArrayTypeUnsafe()) {
            type = array->getElementType();
        } else if(type->isRecordType()) {
            target = llvm::cast<clang::NamedDecl>(entry.getAsBaseOrMember().getPointer());
            if(auto* field = llvm::dyn_cast<clang::FieldDecl>(target)) {
                type = field->getType();
            } else {
                type = base->getASTContext().getCanonicalTagType(
                    llvm::cast<clang::CXXRecordDecl>(target));
            }
        } else {
            return nullptr;
        }
    }
    return target;
}

void stmt_references(const clang::Stmt* S,
                     References& out,
                     types::TemplateResolver* resolver,
                     const clang::CallExpr* call = nullptr) {
    /// [shape setX:1 y:2]
    ///        ^~~~   ^~~~ reference to the method clang resolves; a message
    /// to `id` or `Class` may reach any method of its selector, and clang
    /// picks one of them: a candidate.
    if(auto* OME = llvm::dyn_cast<clang::ObjCMessageExpr>(S)) {
        llvm::SmallVector<clang::SourceLocation, 4> pieces;
        OME->getSelectorLocs(pieces);
        auto kind = decls::objc_untyped(*OME) ? RelationKind::Candidate : RelationKind::Reference;
        const auto* method = decls::objc_message_target(*OME);
        refer_method(out, method, kind, pieces);
        return;
    }

    /// shape.name = @"square";  Shape.count
    ///       ^~~~ reference to the property: a class property's, which
    /// clang reaches through its accessor, or the accessor a method
    /// declares (the getter when both are used); a class receiver names its
    /// class
    if(auto* OPRE = llvm::dyn_cast<clang::ObjCPropertyRefExpr>(S)) {
        if(OPRE->isClassReceiver()) {
            refer(out,
                  decls::objc_class_name(OPRE->getClassReceiver(), OPRE->getReceiverLocation()),
                  RelationKind::Reference,
                  OPRE->getReceiverLocation());
        }
        const clang::NamedDecl* target = nullptr;
        if(OPRE->isExplicitProperty()) {
            target = OPRE->getExplicitProperty();
        } else {
            const auto* accessor = OPRE->isMessagingGetter() ? OPRE->getImplicitPropertyGetter()
                                                             : OPRE->getImplicitPropertySetter();
            const clang::ObjCPropertyDecl* property =
                accessor ? accessor->findPropertyDecl() : nullptr;
            target = property ? static_cast<const clang::NamedDecl*>(property) : accessor;
        }
        refer(out, target, RelationKind::Reference, OPRE->getLocation());
        return;
    }

    /// _generation += 1;
    /// ^~~~ reference; to the property too of one the property synthesizes
    /// with no @synthesize written, which no code declares
    if(auto* OIRE = llvm::dyn_cast<clang::ObjCIvarRefExpr>(S)) {
        refer(out, OIRE->getDecl(), RelationKind::Reference, OIRE->getLocation());
        refer(out,
              decls::objc_unwritten_property(*OIRE->getDecl()),
              RelationKind::Reference,
              OIRE->getLocation());
        return;
    }

    /// @protocol(Drawable)
    ///           ^~~~ reference
    if(auto* OPE = llvm::dyn_cast<clang::ObjCProtocolExpr>(S)) {
        refer(out, OPE->getProtocol(), RelationKind::Reference, OPE->getProtocolIdLoc());
        return;
    }

    /// foo = 1
    ///  ^~~~ reference
    if(auto* DRE = llvm::dyn_cast<clang::DeclRefExpr>(S)) {
        /// if (int x = f())
        ///         ^ clang tests the condition variable through an implicit
        ///           reference at its declaration, which is no use of it
        /// `self` and `_cmd` are keywords as `this` is: no reference.
        auto* var = llvm::dyn_cast<clang::VarDecl>(DRE->getDecl());
        if(var && objc_method_parameter(var)) {
            return;
        }
        if(!var || !var->isCXXCondDecl() || DRE->getLocation() != var->getLocation()) {
            refer_name(out, DRE->getDecl(), RelationKind::Reference, DRE->getNameInfo());
        }
        return;
    }

    /// sizeof...(Ts)
    ///           ^~~~ reference to the pack declaration
    if(auto* SOPE = llvm::dyn_cast<clang::SizeOfPackExpr>(S)) {
        refer(out, SOPE->getPack(), RelationKind::Reference, SOPE->getPackLoc());
        return;
    }

    /// new Foo() / delete p
    /// ^~~~ reference to the operator new / operator delete it selects and
    /// the destructor delete runs; `new` also leads to the constructor,
    /// which the class's name calls.
    if(auto* NE = llvm::dyn_cast<clang::CXXNewExpr>(S)) {
        auto keyword = [&](const clang::NamedDecl* decl) {
            return keyword_after_scope(decl->getASTContext(), NE->getBeginLoc(), NE->isGlobalNew());
        };
        if(auto* op = NE->getOperatorNew()) {
            refer(out, op, RelationKind::Reference, keyword(op));
        }
        /// An implicit constructor has no declaration to lead to.
        if(auto* construct = NE->getConstructExpr()) {
            if(auto* constructor = decls::constructor_of(construct); !constructor->isImplicit()) {
                refer(out, constructor, RelationKind::Implied, keyword(constructor));
            }
        }
        out.append(named_calls(SemanticNode(S)));
        return;
    }
    if(auto* DE = llvm::dyn_cast<clang::CXXDeleteExpr>(S)) {
        auto keyword = [&](const clang::NamedDecl* decl) {
            return keyword_after_scope(decl->getASTContext(),
                                       DE->getBeginLoc(),
                                       DE->isGlobalDelete());
        };
        auto* op = DE->getOperatorDelete();
        if(op) {
            refer(out, op, RelationKind::Reference, keyword(op));
        }
        /// A destroying `operator delete` runs in place of the destructor.
        if(auto type = DE->getDestroyedType();
           !type.isNull() && !(op && op->isDestroyingOperatorDelete())) {
            if(auto* destructor = types::destructor_of(type)) {
                refer(out, destructor, RelationKind::Reference, keyword(destructor));
            }
        }
        return;
    }

    /// Foo value(1); / Foo value{};
    ///          ^~~~ reference to the selected constructor; in `Foo(1)` the
    /// class's name calls it, and the parenthesis leads there
    /// (resolve_references with tree context)
    if(auto* CE = llvm::dyn_cast<clang::CXXConstructExpr>(S)) {
        /// Implicit constructions have no written parens: the reference
        /// carries an invalid location.
        refer(out,
              decls::constructor_of(CE),
              RelationKind::Reference,
              CE->getParenOrBraceRange().getBegin());
        if(llvm::isa<clang::CXXTemporaryObjectExpr>(CE)) {
            out.append(named_calls(SemanticNode(S)));
        }
        return;
    }

    if(auto* reflect = llvm::dyn_cast<clang::CXXReflectExpr>(S)) {
        const auto* target = reflect->getReflectedDecl();
        if(auto* templ = llvm::dyn_cast_if_present<clang::TemplateDecl>(target)) {
            target = template_target(templ);
        }
        refer(out, target, RelationKind::Reference, reflect->getNameLoc());
        return;
    }
    if(auto* splice = types::expression_splice(S)) {
        auto* object = llvm::cast<clang::PseudoObjectExpr>(S);
        if(auto* target = splice_target(object->getResultExpr())) {
            refer(out, target, RelationKind::Reference, object->getBeginLoc());
        } else if(resolver && object->isTypeDependent()) {
            refer(out,
                  resolver->reflected_decl(splice),
                  RelationKind::Guess,
                  splice->getBeginLoc());
        }
        return;
    }

    /// __builtin_offsetof(S, field)
    ///                        ^~~~ reference
    if(auto* OOE = llvm::dyn_cast<clang::OffsetOfExpr>(S)) {
        for(unsigned i = 0; i < OOE->getNumComponents(); i += 1) {
            auto& component = OOE->getComponent(i);
            if(component.getKind() == clang::OffsetOfNode::Field) {
                refer(out, component.getField(), RelationKind::Reference, component.getEndLoc());
            }
        }
        return;
    }

    /// asm goto("" : : : : done)
    ///                     ^~~~ reference; the traversal never enters the
    /// label operands.
    if(auto* GAS = llvm::dyn_cast<clang::GCCAsmStmt>(S)) {
        for(unsigned i = 0; i < GAS->getNumLabels(); i += 1) {
            auto* label = GAS->getLabelExpr(i);
            refer(out, label->getLabel(), RelationKind::Reference, label->getLabelLoc());
        }
        return;
    }

    /// object.value with `__declspec(property)`
    ///         ^~~~ reference
    if(auto* MSPRE = llvm::dyn_cast<clang::MSPropertyRefExpr>(S)) {
        refer(out, MSPRE->getPropertyDecl(), RelationKind::Reference, MSPRE->getMemberLoc());
        return;
    }

    /// goto done; / done: ... / &&done
    ///      ^~~~ reference / definition / reference
    if(auto* GS = llvm::dyn_cast<clang::GotoStmt>(S)) {
        refer(out, GS->getLabel(), RelationKind::Reference, GS->getLabelLoc());
        return;
    }
    if(auto* LS = llvm::dyn_cast<clang::LabelStmt>(S)) {
        refer(out, LS->getDecl(), RelationKind::Definition, LS->getIdentLoc());
        return;
    }
    if(auto* ALE = llvm::dyn_cast<clang::AddrLabelExpr>(S)) {
        refer(out, ALE->getLabel(), RelationKind::Reference, ALE->getLabelLoc());
        return;
    }

    /// a == b rewritten from operator<=> / defaulted operator==
    ///   ^~~~ reference to the rewritten-to operator
    if(auto* RBO = llvm::dyn_cast<clang::CXXRewrittenBinaryOperator>(S)) {
        auto decomposed = RBO->getDecomposedForm();
        if(auto* call =
               llvm::dyn_cast_if_present<clang::CXXOperatorCallExpr>(decomposed.InnerBinOp)) {
            if(auto* callee = call->getDirectCallee()) {
                refer(out, callee, RelationKind::Reference, RBO->getOperatorLoc());
            }
        }
        return;
    }

    /// Foo foo{.bar = 1};
    ///          ^~~~ reference
    /// Every designator is emitted with its own location; consumers match
    /// by position, so nested designators need no outer-wins heuristic.
    if(auto* DIE = llvm::dyn_cast<clang::DesignatedInitExpr>(S)) {
        for(const auto& designator: DIE->designators()) {
            if(designator.isFieldDesignator()) {
                refer(out,
                      designator.getFieldDecl(),
                      RelationKind::Reference,
                      designator.getFieldLoc());
            }
        }
        return;
    }

    /// foo.bar
    ///      ^~~~ reference
    /// An invalid member location means an implicit member expr, e.g. the
    /// implicit `operator bool` call in `if(x)`. A member of an anonymous
    /// struct or union is reached through an access of the anonymous one,
    /// written at the member's name, which names the member alone.
    if(auto* ME = llvm::dyn_cast<clang::MemberExpr>(S)) {
        auto* field = llvm::dyn_cast<clang::FieldDecl>(ME->getMemberDecl());
        if(!field || !field->isAnonymousStructOrUnion()) {
            refer_name(out, ME->getMemberDecl(), RelationKind::Reference, ME->getMemberNameInfo());
        }
        return;
    }

    /// std::is_same<T, U>::value
    ///                       ^~~~ guess
    if(auto* DSDRE = llvm::dyn_cast<clang::DependentScopeDeclRefExpr>(S)) {
        if(resolver) {
            if(call) {
                refer_candidates(out,
                                 resolver->callees(call),
                                 DSDRE->getNameInfo(),
                                 RelationKind::Guess);
            } else {
                refer_candidates(out,
                                 resolver->lookup(DSDRE),
                                 DSDRE->getNameInfo(),
                                 RelationKind::Guess);
            }
        }
        return;
    }

    /// foo(...) / obj.foo(...) where foo names an overload set — clang
    /// already stores the candidates.
    if(auto* OE = llvm::dyn_cast<clang::OverloadExpr>(S)) {
        if(auto* splice = OE->getSpliceOperand()) {
            if(resolver && OE->decls_begin() == OE->decls_end()) {
                if(auto* templ = llvm::dyn_cast_if_present<clang::TemplateDecl>(
                       resolver->reflected_decl(splice))) {
                    refer(out, template_target(templ), RelationKind::Guess, splice->getBeginLoc());
                }
            }
            for(const auto* decl: OE->decls()) {
                auto* templ = llvm::cast<clang::TemplateDecl>(decl->getUnderlyingDecl());
                refer(out, template_target(templ), RelationKind::Reference, splice->getBeginLoc());
            }
            return;
        }
        if(!resolver) {
            refer_candidates(out, OE->decls(), OE->getNameInfo(), RelationKind::Candidate);
            return;
        }
        if(!call) {
            refer_candidates(out,
                             resolver->overloads(OE),
                             OE->getNameInfo(),
                             RelationKind::Candidate);
            return;
        }
        /// As a callee, the candidate set shrinks to the overloads that can
        /// accept the call's argument count. What the definition's lookup
        /// found is certain; what argument-dependent lookup adds for the
        /// arguments' resolved types is the resolver's guess.
        llvm::SmallVector<const clang::NamedDecl*, 4> found;
        llvm::SmallVector<const clang::NamedDecl*, 4> guessed;
        for(const auto* callee: resolver->callees(call)) {
            bool visible = ranges::any_of(OE->decls(), [&](const clang::NamedDecl* decl) {
                return decl->getUnderlyingDecl() == callee->getUnderlyingDecl();
            });
            (visible ? found : guessed).push_back(callee);
        }
        refer_candidates(out, found, OE->getNameInfo(), RelationKind::Candidate);
        refer_candidates(out, guessed, OE->getNameInfo(), RelationKind::Guess);
        return;
    }

    /// obj(args) / obj[i] with overloaded operators — the traversal skips
    /// these calls' implicit callee references, so the punctuation token has
    /// no other occurrence source.
    if(auto* OCE = llvm::dyn_cast<clang::CXXOperatorCallExpr>(S)) {
        auto op = OCE->getOperator();
        if(op == clang::OO_Call || op == clang::OO_Subscript) {
            /// The callee reference sits on the opening token and
            /// getOperatorLoc on the closing one; anchor both.
            refer(out,
                  OCE->getDirectCallee(),
                  RelationKind::Reference,
                  OCE->getCallee()->getExprLoc());
            refer(out, OCE->getDirectCallee(), RelationKind::Reference, OCE->getOperatorLoc());
        }
        return;
    }

    /// t.foo / this->foo where the base type is dependent
    ///   ^~~~ guess, resolved through the template resolver
    if(auto* DSME = llvm::dyn_cast<clang::CXXDependentScopeMemberExpr>(S)) {
        if(resolver) {
            if(auto* splice = DSME->getSpliceOperand()) {
                for(auto* target: resolver->lookup(DSME)) {
                    auto* templ = llvm::dyn_cast<clang::TemplateDecl>(target);
                    refer(out,
                          templ ? template_target(templ) : target,
                          RelationKind::Guess,
                          splice->getBeginLoc());
                }
                return;
            }
            if(call) {
                refer_candidates(out,
                                 resolver->callees(call),
                                 DSME->getMemberNameInfo(),
                                 RelationKind::Guess);
            } else {
                refer_candidates(out,
                                 resolver->lookup(DSME),
                                 DSME->getMemberNameInfo(),
                                 RelationKind::Guess);
            }
        }
        return;
    }

    /// The rest spell no name at all.

    /// static_cast<double>(m) / (double)m / double(m)
    /// ^~~~ reference to the conversion function the cast calls
    if(auto* NCE = llvm::dyn_cast<clang::CXXNamedCastExpr>(S)) {
        refer_conversion(out, NCE, NCE->getOperatorLoc());
        return;
    }
    if(auto* CSCE = llvm::dyn_cast<clang::CStyleCastExpr>(S)) {
        refer_conversion(out, CSCE, CSCE->getLParenLoc());
        return;
    }
    /// Widget(1)
    /// ^~~~ reference to the constructor the class's name calls
    /// Target(source) / double(m)
    ///       ^          ^~~~ reference to the conversion function the cast
    /// calls: after a type's name, the name a conversion function has, at
    /// the parenthesis, as at a C-style cast's
    if(auto* FCE = llvm::dyn_cast<clang::CXXFunctionalCastExpr>(S)) {
        out.append(named_calls(SemanticNode(S)));
        refer_conversion(out,
                         FCE,
                         name_location(*FCE->getTypeInfoAsWritten()).isValid()
                             ? FCE->getLParenLoc()
                             : FCE->getBeginLoc());
        return;
    }

    /// Widget(value) inside a template, `value` dependent
    /// ^~~~ guess at the constructors it may run
    if(llvm::isa<clang::CXXUnresolvedConstructExpr>(S)) {
        out.append(named_calls(SemanticNode(S)));
        return;
    }

    /// if(guard) / !guard / guard && other / guard ? a : b
    ///   ^~~~ reference to the conversion function testing the operand
    if(auto* IS = llvm::dyn_cast<clang::IfStmt>(S)) {
        refer_conversion(out, IS->getCond(), IS->getLParenLoc());
        return;
    }
    if(auto* WS = llvm::dyn_cast<clang::WhileStmt>(S)) {
        refer_conversion(out, WS->getCond(), WS->getLParenLoc());
        return;
    }
    if(auto* SS = llvm::dyn_cast<clang::SwitchStmt>(S)) {
        refer_conversion(out, SS->getCond(), SS->getLParenLoc());
        return;
    }
    if(auto* FS = llvm::dyn_cast<clang::ForStmt>(S)) {
        refer_conversion(out, FS->getCond(), FS->getLParenLoc());
        return;
    }
    /// do {} while(guard) — the statement keeps no `(` of its own.
    if(auto* DS = llvm::dyn_cast<clang::DoStmt>(S)) {
        refer_conversion(out, DS->getCond(), DS->getWhileLoc());
        return;
    }
    if(auto* UO = llvm::dyn_cast<clang::UnaryOperator>(S)) {
        if(UO->getOpcode() == clang::UO_LNot) {
            refer_conversion(out, UO->getSubExpr(), UO->getOperatorLoc());
        }
        return;
    }
    if(auto* BO = llvm::dyn_cast<clang::BinaryOperator>(S)) {
        if(BO->isLogicalOp()) {
            refer_conversion(out, BO->getLHS(), BO->getOperatorLoc());
            refer_conversion(out, BO->getRHS(), BO->getOperatorLoc());
        }
        return;
    }
    if(auto* CO = llvm::dyn_cast<clang::ConditionalOperator>(S)) {
        refer_conversion(out, CO->getCond(), CO->getQuestionLoc());
        return;
    }

    /// for(auto x: range) — the traversal records only the written parts;
    /// the generated begin/end variables, the `!=` and `++` calls and the
    /// loop variable's `*__begin` initializer have no nodes. The `:` leads
    /// to the `begin` and `end` the loop calls.
    if(auto* FRS = llvm::dyn_cast<clang::CXXForRangeStmt>(S)) {
        refer_calls_named(out, FRS->getBeginStmt(), {"begin"}, FRS->getColonLoc());
        refer_calls_named(out, FRS->getEndStmt(), {"end"}, FRS->getColonLoc());
        return;
    }

    /// 12_i — a leaf: the suffix cannot be split off its token, so the
    /// whole literal token references the operator.
    if(auto* UDL = llvm::dyn_cast<clang::UserDefinedLiteral>(S)) {
        refer(out,
              llvm::dyn_cast_if_present<clang::NamedDecl>(UDL->getCalleeDecl()),
              RelationKind::Reference,
              UDL->getBeginLoc());
        return;
    }

    if(auto* CSE = llvm::dyn_cast<clang::CoroutineSuspendExpr>(S)) {
        /// co_await value
        /// ^~~~ reference to the `operator co_await` it selects and the
        /// awaiter's methods it calls
        if(llvm::isa<clang::CoawaitExpr>(CSE)) {
            if(auto* call =
                   llvm::dyn_cast<clang::CallExpr>(CSE->getCommonExpr()->IgnoreImplicit())) {
                if(auto* callee = call->getDirectCallee();
                   callee && callee->getOverloadedOperator() == clang::OO_Coawait) {
                    refer(out, callee, RelationKind::Reference, CSE->getKeywordLoc());
                }
            }
            for(auto* call: {CSE->getReadyExpr(), CSE->getSuspendExpr(), CSE->getResumeExpr()}) {
                refer_calls_named(out,
                                  call,
                                  {"await_ready", "await_suspend", "await_resume"},
                                  CSE->getKeywordLoc());
            }
        }
        return;
    }
    /// co_return value;
    /// ^~~~ reference to the promise's `return_value` or `return_void`
    if(auto* CRS = llvm::dyn_cast<clang::CoreturnStmt>(S)) {
        refer_calls_named(out,
                          CRS->getPromiseCall(),
                          {"return_value", "return_void"},
                          CRS->getKeywordLoc());
        return;
    }
    // LIMITATION: a RecoveryExpr carries no name: a variable whose type
    // failed to resolve (a misspelled type, a missing include) has no
    // reference at its uses, so no navigation from them; a lookup by name
    // would be a guess, and clice does not guess.
}

/// The references a token spells, as name occurrences.
llvm::SmallVector<NameOccurrence, 2> spelled(const References& references) {
    llvm::SmallVector<NameOccurrence, 2> out;
    for(auto& reference: references) {
        if(reference.location.isValid()) {
            out.push_back({reference.decl,
                           reference.kind,
                           reference.location,
                           reference.name_end,
                           reference.later_piece,
                           reference.outranked});
        }
    }
    return out;
}

}  // namespace

llvm::SmallVector<Reference, 2> resolve_references(const Semantics& semantics,
                                                   std::uint32_t index,
                                                   types::TemplateResolver* resolver) {
    auto& entry = semantics.node(index);

    /// A dependent name used as a callee resolves against the call, so the
    /// candidate set can be filtered by arity. Walk up through the wrapper
    /// nodes the tree keeps for parent chains.
    if(auto* S = entry.node.get<clang::Stmt>();
       S && llvm::isa<clang::OverloadExpr,
                      clang::DependentScopeDeclRefExpr,
                      clang::CXXDependentScopeMemberExpr>(S)) {
        for(auto parent = entry.parent; parent != Semantics::invalid;
            parent = semantics.node(parent).parent) {
            auto* PS = semantics.node(parent).node.get<clang::Stmt>();
            if(!PS) {
                break;
            }
            if(auto* CE = llvm::dyn_cast<clang::CallExpr>(PS)) {
                if(CE->getCallee()->IgnoreParenImpCasts() == S) {
                    References out;
                    stmt_references(S, out, resolver, CE);
                    return out;
                }
                break;
            }
            if(!llvm::isa<clang::ParenExpr, clang::ImplicitCastExpr>(PS)) {
                break;
            }
        }
    }

    /// @selector(setX:y:)
    ///           ^~~~ ^ candidate reference to the methods of the selector:
    /// clang resolves none, and names here the class around it has
    // LIMITATION: outside a method `@selector(...)` names no method: no
    // class says whose. A selector passed from a function or a global
    // initializer has no references, hover or definition.
    if(const auto* selector =
           llvm::dyn_cast_if_present<clang::ObjCSelectorExpr>(entry.node.get<clang::Stmt>())) {
        References out;
        if(const auto* method = objc_selector_target(semantics, index)) {
            refer_method(out,
                         method,
                         RelationKind::Candidate,
                         decls::objc_selector_pieces(*selector, method->getASTContext()));
        }
        return out;
    }

    auto out = resolve_references(entry.node, resolver);
    /// Widget(1) / new const Widget(1) / : Base(1)
    /// ^~~~ the class gives way to the constructor its name calls
    auto calls = named_calls(semantics, index);
    for(auto& reference: out) {
        reference.outranked = ranges::any_of(calls, [&](const Reference& call) {
            return call.location == reference.location;
        });
    }
    if(const auto* construct = entry.node.get<clang::CXXConstructExpr>();
       construct && calling_name(semantics, index).isValid()) {
        for(auto& reference: out) {
            if(reference.location == construct->getParenOrBraceRange().getBegin()) {
                reference.kind = RelationKind::Implied;
            }
        }
    }
    return out;
}

const clang::ObjCMethodDecl* objc_selector_target(const Semantics& semantics, std::uint32_t index) {
    const auto* selector = semantics.node(index).node.get<clang::ObjCSelectorExpr>();
    for(auto parent = semantics.node(index).parent; selector && parent != Semantics::invalid;
        parent = semantics.node(parent).parent) {
        const auto* method = semantics.node(parent).node.get<clang::ObjCMethodDecl>();
        if(const auto* objc_class =
               method ? decls::objc_class(method->getDeclContext()) : nullptr) {
            return decls::objc_selector_method(*objc_class, selector->getSelector());
        }
    }
    return nullptr;
}

llvm::SmallVector<NameOccurrence, 2> resolve_occurrences(const Semantics& semantics,
                                                         std::uint32_t index,
                                                         types::TemplateResolver* resolver) {
    return spelled(resolve_references(semantics, index, resolver));
}

References named_calls(const Semantics& semantics, std::uint32_t index) {
    if(!semantics.node(index).node.get<clang::TypeLoc>()) {
        return {};
    }
    auto owner = semantics.node(index).parent;
    while(owner != Semantics::invalid) {
        const auto* type = semantics.node(owner).node.get<clang::TypeLoc>();
        if(!type || !type->getAs<clang::QualifiedTypeLoc>()) {
            break;
        }
        owner = semantics.node(owner).parent;
    }
    if(owner == Semantics::invalid) {
        return {};
    }
    return named_calls(semantics.node(owner).node);
}

clang::SourceLocation calling_name(const Semantics& semantics, std::uint32_t index) {
    const auto* construct = semantics.node(index).node.get<clang::CXXConstructExpr>();
    assert(construct && "a construction's node");
    // A cast, a new-expression or an initializer writes the construction it
    // holds, which clang wraps in what it needs to destroy the temporary.
    auto owner = index;
    if(!llvm::isa<clang::CXXTemporaryObjectExpr>(construct)) {
        owner = semantics.node(index).parent;
        while(owner != Semantics::invalid && llvm::isa_and_present<clang::FullExpr,
                                                                   clang::MaterializeTemporaryExpr,
                                                                   clang::CXXBindTemporaryExpr,
                                                                   clang::ImplicitCastExpr>(
                                                 semantics.node(owner).node.get<clang::Stmt>())) {
            owner = semantics.node(owner).parent;
        }
        if(owner == Semantics::invalid) {
            return {};
        }
    }
    auto construction = construction_of(semantics.node(owner).node);
    if(!construction || construction->construct != construct) {
        return {};
    }
    auto calls = named_calls(semantics.node(owner).node);
    return calls.empty() ? clang::SourceLocation() : calls.front().location;
}

bool is_written(const Semantics& semantics, std::uint32_t index) {
    auto& entry = semantics.node(index);
    if(auto* init = entry.node.get<clang::CXXCtorInitializer>()) {
        return init->isAnyMemberInitializer();
    }
    auto* expr = entry.node.get<clang::Expr>();
    if(llvm::isa_and_present<clang::DesignatedInitExpr>(expr)) {
        return true;
    }
    if(!llvm::isa_and_present<clang::DeclRefExpr,
                              clang::MemberExpr,
                              clang::ObjCIvarRefExpr,
                              clang::ObjCPropertyRefExpr>(expr)) {
        return false;
    }

    // The statement enclosing node `at` past parentheses and implicit casts.
    auto enclosing = [&](std::uint32_t at) -> std::pair<const clang::Stmt*, std::uint32_t> {
        for(auto i = semantics.node(at).parent; i != Semantics::invalid;
            i = semantics.node(i).parent) {
            const auto* stmt = semantics.node(i).node.get<clang::Stmt>();
            if(!llvm::isa_and_present<clang::ParenExpr, clang::ImplicitCastExpr>(stmt)) {
                return {stmt, i};
            }
        }
        return {nullptr, Semantics::invalid};
    };
    auto [parent, parent_index] = enclosing(index);
    if(!parent) {
        return false;
    }
    auto is_expr = [&](const clang::Expr* operand) {
        return operand->IgnoreParenImpCasts() == expr;
    };
    // A template parameter may turn const in an instantiation, and a
    // function is no object a callee could modify.
    auto is_mutable = [](clang::QualType type) {
        return !type.isConstQualified() && !type->isDependentType() && !type->isFunctionType();
    };
    auto to_mutable = [&](clang::QualType type) {
        return type->isPointerType() && is_mutable(type->getPointeeType());
    };

    if(auto* op = llvm::dyn_cast<clang::BinaryOperator>(parent)) {
        return op->isAssignmentOp() && is_expr(op->getLHS());
    }
    if(auto* op = llvm::dyn_cast<clang::UnaryOperator>(parent)) {
        if(op->getOpcode() != clang::UO_AddrOf) {
            return op->isIncrementDecrementOp();
        }
        const auto* call = enclosing(parent_index).first;
        return call && ranges::any_of(decls::parameter_bindings(call),
                                      [&](const decls::ParameterBinding& binding) {
                                          return binding.argument->IgnoreParenImpCasts() == op &&
                                                 to_mutable(binding.forwarded->getType());
                                      });
    }

    if(auto* call = llvm::dyn_cast<clang::CXXOperatorCallExpr>(parent);
       call && is_expr(call->getArg(0))) {
        auto op = call->getOperator();
        return call->isAssignmentOp() || op == clang::OO_PlusPlus || op == clang::OO_MinusMinus;
    }
    return ranges::any_of(
        decls::parameter_bindings(parent),
        [&](const decls::ParameterBinding& binding) {
            auto type = binding.forwarded->getType();
            return is_expr(binding.argument) &&
                   ((binding.mutable_reference() && is_mutable(type.getNonReferenceType())) ||
                    (expr->getType()->isArrayType() && to_mutable(type)));
        });
}

bool NameOccurrence::owns_whole_name() const {
    return decl->getDeclName().getNameKind() != clang::DeclarationName::CXXConversionFunctionName;
}

clang::SourceLocation keyword_after_scope(const clang::ASTContext& context,
                                          clang::SourceLocation begin,
                                          bool global_qualified) {
    if(!global_qualified || begin.isInvalid() || begin.isMacroID()) {
        return begin;
    }
    auto token =
        clang::Lexer::findNextToken(begin, context.getSourceManager(), context.getLangOpts());
    return token ? token->getLocation() : begin;
}

clang::SourceRange written_name(const clang::DeclarationNameInfo& name,
                                const clang::ASTContext& context) {
    auto& SM = context.getSourceManager();
    auto location = name.getLoc();
    switch(name.getName().getNameKind()) {
        case clang::DeclarationName::CXXDestructorName: {
            if(auto* type = name.getNamedTypeInfo()) {
                return {location, type->getTypeLoc().getBeginLoc()};
            }
            return location;
        }
        case clang::DeclarationName::CXXOperatorName:
        case clang::DeclarationName::CXXConversionFunctionName:
        case clang::DeclarationName::CXXLiteralOperatorName: {
            if(location.isValid() &&
               std::strncmp(SM.getCharacterData(SM.getSpellingLoc(location)), "operator", 8) == 0) {
                return {location, name.getEndLoc()};
            }
            return location;
        }
        default: {
            return location;
        }
    }
}

llvm::SmallVector<Reference, 2> resolve_references(const SemanticNode& node,
                                                   types::TemplateResolver* resolver) {
    References out;

    switch(node.kind()) {
        case SemanticNode::Kind::Decl: {
            decl_references(node.get<clang::Decl>(), out, resolver);
            break;
        }

        case SemanticNode::Kind::Stmt: {
            stmt_references(node.get<clang::Stmt>(), out, resolver);
            break;
        }

        case SemanticNode::Kind::TypeLoc: {
            type_loc_references(*node.get<clang::TypeLoc>(), out, resolver);
            break;
        }

        case SemanticNode::Kind::NestedNameSpecifierLoc: {
            nns_references(*node.get<clang::NestedNameSpecifierLoc>(), out);
            break;
        }

        case SemanticNode::Kind::CtorInitializer: {
            /// Foo() : bar(1) {}
            ///          ^~~~ reference
            auto* init = node.get<clang::CXXCtorInitializer>();
            if(init->isAnyMemberInitializer()) {
                refer(out,
                      init->getAnyMember(),
                      RelationKind::Reference,
                      init->getMemberLocation());
            }
            /// Foo() : Base(1) {} / Foo() : Foo(1) {}
            ///         ^~~~ reference to the constructor it calls
            out.append(named_calls(node));
            break;
        }

        case SemanticNode::Kind::TemplateArgumentLoc: {
            /// Foo<Bar> where the argument is itself a template name
            ///      ^~~~ reference
            auto& TAL = *node.get<clang::TemplateArgumentLoc>();
            auto kind = TAL.getArgument().getKind();
            if(kind == clang::TemplateArgument::Template ||
               kind == clang::TemplateArgument::TemplateExpansion) {
                auto template_name = TAL.getArgument().getAsTemplateOrTemplatePattern();
                if(auto* TD = template_name.getAsTemplateDecl()) {
                    refer(out, TD, RelationKind::Reference, TAL.getTemplateNameLoc());
                }
            }
            break;
        }

        case SemanticNode::Kind::ConceptReference: {
            /// requires Foo<T>;
            ///            ^~~~ reference
            auto* reference = node.get<clang::ConceptReference>();
            refer(out,
                  reference->getNamedConcept(),
                  RelationKind::Reference,
                  reference->getConceptNameLoc());
            break;
        }

        case SemanticNode::Kind::Attr: {
            /// __attribute__((cleanup(fn))) — the attribute stores the
            /// function itself, not an expression the traversal would record.
            if(auto* CA = node.get<clang::CleanupAttr>()) {
                refer(out, CA->getFunctionDecl(), RelationKind::Reference, CA->getArgLoc());
            }
            break;
        }

        default: {
            break;
        }
    }

    return out;
}

}  // namespace clice
