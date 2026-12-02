void shift(int by);
void move() { shift(1); }
void shift(int by);

void turn(int by) {}
void spin() { turn(1); }
void turn(int by);

void slide(int by, int scale);
void glide() { slide(1, 2); }
void slide(int by, int scale = 1) {}
