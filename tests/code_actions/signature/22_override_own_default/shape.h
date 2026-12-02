#pragma once
struct Shape {
    virtual double area(double scale = 1) const = 0;
    virtual ~Shape() = default;
};

struct Square : Shape {
    double area(double scale = 2) const override { return scale; }
};
