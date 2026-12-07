#pragma once

template <class T>
struct Box {
    template <class U>
    Box(U) {}
};

template <class T>
Box(T) -> Box<T>;
