// Each declaration adds a default the other does not write: where a new one
// goes cannot be told.

int area(int width, int height = 1);
int area(int width = 1, int height);

int area(int width, int height) { return width * height; }

int use() { return area(2, 3); }
