/// A function body as the actions moving code within it read it: the
/// block statement an expression belongs to, whether the statement
/// evaluates it once and what it evaluates first, and what each use of a
/// variable does to it. Extracting a variable, inlining one and
/// extracting a function stand on it.

module clice:feature.code_actions.body;

import :compile.compilation;
import :support.prelude;
import :syntax.token;

namespace clice::feature::action {

/// What evaluating an expression may do besides computing its value.
enum class Effects : std::uint8_t {
    None,
    /// It calls a function, which may do anything.
    Possible,
    /// It writes: an assignment, an increment or decrement, a `new`, a
    /// `delete`, a `throw`.
    Definite,
};

Effects effects(clang::ASTContext& context, const clang::Stmt* stmt);

/// What a use of a variable does to it.
enum class Use : std::uint8_t {
    /// Reads its value, or binds a reference to const to it.
    Read,
    /// Assigns, increments or decrements it.
    Write,
    /// Binds a reference to non-const to it, or calls a non-const member
    /// function on it: the callee or the reference may write it later.
    Bind,
    /// Takes its address, by `&`, an array's decay or a lambda's capture by
    /// reference: it may be written through the pointer at any time.
    Address,
};

/// The statement of a block an expression is in: a declaration placed
/// right before it is in scope wherever the expression is.
struct Hoisting {
    const clang::CompoundStmt* block;
    const clang::Stmt* statement;
};

/// The statements of a function body with the parent of each, as their
/// children link them: a variable's initializer under its declaration
/// statement, a lambda's captures and body under the lambda.
class Body {
public:
    explicit Body(const clang::Stmt* body);

    Body(const Body&) = delete;
    Body& operator=(const Body&) = delete;

    const clang::Stmt* root() const {
        return body;
    }

    const clang::Stmt* parent(const clang::Stmt* stmt) const {
        return parents.lookup(stmt);
    }

    /// The outermost of the nodes clang wraps an operand in — conversions,
    /// temporaries, the cleanups of a full expression — `stmt` itself when
    /// none does.
    const clang::Stmt* outer_implicit(const clang::Stmt* stmt) const;

    /// The statement of the innermost block holding `expr`, when computing
    /// `expr` right before that statement means what computing it in place
    /// does: the statement evaluates it exactly once each time it runs —
    /// not under `&&`, `||` or `?:`, not in a loop's condition, not in an
    /// unevaluated or constant operand — and nothing it evaluates first
    /// could change what `expr` computes or see what `expr` changes.
    std::optional<Hoisting> hoisting(clang::ASTContext& context, const clang::Expr* expr) const {
        return hoisting(context, expr, expr, false);
    }

    /// The statement of the innermost block holding `at`, when computing
    /// `computed` in place of `at` means what computing it right before
    /// that statement does, as inlining a variable puts its initializer at
    /// a use: the same conditions, and nothing the statement evaluates in
    /// no order with `at` could interfere with it either.
    std::optional<Hoisting> sinking(clang::ASTContext& context,
                                    const clang::Expr* at,
                                    const clang::Expr* computed) const {
        return hoisting(context, at, computed, true);
    }

    /// Whether `expr` is computed at run time where it stands: under the
    /// body's statements, outside the operands of `sizeof`, `decltype` and
    /// the like, and outside constant expressions.
    bool evaluated(const clang::Expr* expr) const;

    /// Whether `expr` counts as written, not only as the value it computes:
    /// a null pointer constant, a constant a braced list narrows, or an
    /// operand of one. A variable or a call holding the value is neither.
    bool constant_needed(clang::ASTContext& context, const clang::Expr* expr) const;

    /// The type the value of the bit-field `expr` is promoted to where it
    /// is read, null where it is read as its own type (an argument an
    /// overload is chosen for).
    clang::QualType promoted_read(clang::ASTContext& context, const clang::Expr* expr) const;

    /// Whether what `expr` computes, kept as `kept` past its full
    /// expression, may refer to a temporary `expr` creates, which ends with
    /// it (may_refer).
    bool dangles(const clang::Expr* expr, clang::QualType kept) const;

    /// What `name` does to the variable it names.
    Use use(const clang::DeclRefExpr* name) const;

    /// Whether the variables keep their values through the statements of
    /// `region`, taken whole: none is written there, and none has a
    /// reference or a pointer to it anywhere in the body, through which a
    /// call could write it.
    bool unchanged(llvm::ArrayRef<const clang::VarDecl*> locals,
                   llvm::ArrayRef<const clang::Stmt*> region) const;

    /// Each expression under `stmt` the walk of `visit` reaches, `stmt`
    /// itself first, a lambda's captures and body included, the operands a
    /// type holds (decltype, a template argument) not.
    static void for_each_expr(const clang::Stmt* stmt,
                              llvm::function_ref<void(const clang::Expr*)> visit);

private:
    std::optional<Hoisting> hoisting(clang::ASTContext& context,
                                     const clang::Expr* at,
                                     const clang::Expr* computed,
                                     bool sinking) const;

    const clang::Stmt* body;

    llvm::DenseMap<const clang::Stmt*, const clang::Stmt*> parents;
};

/// The local variables whose values `expr` reads, when it reads nothing
/// else a call could change: no global, nothing through a pointer, a
/// reference or `this`, and no call, which may read them (one clang finds
/// free of effects, a `pure` one, too); constants, enumerators and
/// functions aside. When
/// `designates`, `expr` is an lvalue standing for the object it names
/// rather than its value: the variable that object belongs to (`a` of
/// `a.items[i]`) is not read.
std::optional<llvm::SmallVector<const clang::VarDecl*, 4>> local_reads(const clang::Expr* expr,
                                                                       bool designates);

/// Whether a value of `type` may refer to another object: a reference, a
/// pointer or an object of a class not owning what it holds (trivially
/// destroyed, or a pointer type: `std::string_view`).
bool may_refer(clang::QualType type);

/// The names declared under the statements visited, those a macro's
/// expansion declares included, and whether a using-directive there brings
/// in more.
struct DeclaredNames : clang::RecursiveASTVisitor<DeclaredNames> {
    bool VisitNamedDecl(clang::NamedDecl* decl) {
        if(auto* identifier = decl->getIdentifier()) {
            names.insert(identifier->getName());
        }
        directive |= llvm::isa<clang::UsingDirectiveDecl>(decl);
        return true;
    }

    llvm::StringSet<> names;

    bool directive = false;
};

/// Whether a jump from elsewhere may land among `statements`, outside the
/// lambdas there: at a label, or a `case` of a switch around them.
bool entered_by_jump(llvm::ArrayRef<const clang::Stmt*> statements);

/// The function the code at `context` runs in, past the lambdas holding
/// it: the one declared at namespace or class scope, or the member of a
/// local class.
const clang::FunctionDecl* outermost_function(const clang::DeclContext* context);

/// The focus-file text of `expr`, in `body`, an edit may replace: written
/// outside macros, or a macro's whole expansion when `expr` is all of it,
/// or written in one argument of a macro whose expansion neither
/// stringizes nor pastes and holds that argument once.
std::optional<LocalSourceRange> replaceable_range(CompilationUnit& unit,
                                                  const Body& body,
                                                  const clang::Expr* expr);

/// `base`, else `base2`, `base3`…: the first name no identifier of the
/// focus file's text in `within` spells, no macro was ever defined as and
/// `taken` does not report.
std::string fresh_name(CompilationUnit& unit,
                       llvm::StringRef base,
                       LocalSourceRange within,
                       llvm::function_ref<bool(llvm::StringRef)> taken = nullptr);

/// Whether the macros the focus-file text `moved` invokes, and the names
/// it spells, mean the same at offset `to`, and those of the text between
/// keep their meaning there: no `#define` or `#undef` of one lies between,
/// nor moves past them.
bool same_macros(CompilationUnit& unit, LocalSourceRange moved, std::uint32_t to);

/// `text` to replace `range` of `content`, a space added on a side where
/// it would otherwise run into a token written flush against the range:
/// an identifier, or what a number would take in.
std::string separated(llvm::StringRef content, LocalSourceRange range, std::string text);

}  // namespace clice::feature::action
