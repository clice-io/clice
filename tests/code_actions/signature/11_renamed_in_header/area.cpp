#include "area.h"
int area(int width, int height) {
    int doubled = width * 2;
    return doubled * height;
}

int volume(int side, int d) try {
    return side * d;
} catch(int code) {
    int fallback = code;
    return fallback;
}
