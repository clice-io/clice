#include "node.h"
#include "expr.h"

Subscript first(Expr<int>&& expr) {
    return Subscript(static_cast<Expr<int>&&>(expr));
}
