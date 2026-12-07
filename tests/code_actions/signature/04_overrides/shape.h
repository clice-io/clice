#pragma once
struct Shape {
    virtual double area(double scale) const = 0;
    virtual ~Shape() = default;
};

struct Square : Shape {
    double side = 1;
    double area(double scale) const override;
};
