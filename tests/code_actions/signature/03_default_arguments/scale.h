#pragma once
constexpr int base = 0;
constexpr int operator""_steps(unsigned long long steps) { return static_cast<int>(steps); }
constexpr int operator""_steps(wchar_t steps) { return static_cast<int>(steps); }
int scale(int value, int factor = 2);
