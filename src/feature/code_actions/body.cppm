/// A function body as the actions moving code within it read it: the
/// block statement an expression belongs to, and whether a use of a
/// variable writes it. Extracting a variable, inlining one and extracting
/// a function stand on it.

module clice:feature.code_actions.body;

import :compile.compilation;
import :support.prelude;
import :syntax.token;

namespace clice::feature::action {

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

    /// The statement of the innermost block holding `expr`, when that
    /// statement computes `expr` once, before anything else of it runs
    /// conditionally: not under `&&`, `||` or `?:`, not in a branch, a
    /// loop or a lambda.
    std::optional<Hoisting> hoisting(const clang::Expr* expr) const;

    /// Whether `name` may write the variable it names: an assignment, an
    /// increment, its address taken, a reference to non-const bound to it,
    /// a non-const member function called on it.
    bool written(const clang::DeclRefExpr* name) const;

    /// The statements of `block` from the one holding `first` to the one
    /// holding `last`.
    llvm::ArrayRef<const clang::Stmt*> statements(const clang::CompoundStmt* block,
                                                  const clang::Stmt* first,
                                                  const clang::Stmt* last) const;

    /// Whether nothing in `region`, outside `skipped`, writes a variable
    /// `expr` names: `expr` computes there what it computes before.
    bool unchanged(const clang::Expr* expr,
                   llvm::ArrayRef<const clang::Stmt*> region,
                   llvm::ArrayRef<const clang::Expr*> skipped = {}) const;

    /// Each expression under `stmt`, `stmt` itself first, a lambda's
    /// captures and body included, the operands a type holds (decltype, a
    /// template argument) not.
    static void for_each_expr(const clang::Stmt* stmt,
                              llvm::function_ref<void(const clang::Expr*)> visit);

private:
    const clang::Stmt* body;

    llvm::DenseMap<const clang::Stmt*, const clang::Stmt*> parents;
};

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

/// `text` to replace `range` of `content`, a space added on a side where
/// it would otherwise run into an identifier written flush against the
/// range.
std::string separated(llvm::StringRef content, LocalSourceRange range, std::string text);

}  // namespace clice::feature::action
