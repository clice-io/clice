int area(int width, int height);

int area(int width, int height) {
    int doubled = width * 2;
    return doubled * width * height;
}

int other() { return area(1, 2); }
