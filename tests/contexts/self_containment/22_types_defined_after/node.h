#pragma once

template <typename T>
struct Box {
    template <typename U>
    static Box make(U&& value) {
        return {new T(static_cast<U&&>(value))};
    }

    T* pointer;
};

template <typename T>
class Expr;

struct Subscript {
    explicit Subscript(Expr<int>&& expr) :
        box{Box<Expr<int>>::make(static_cast<Expr<int>&&>(expr))} {}

    Box<Expr<int>> box;
};
