// A method called on a const object is const; one its own class calls goes
// under the class's private section.
class Canvas {
public:
    void draw() const {
        this->§(own)prepare(1);
    }
};

bool check(const Canvas& shown) {
    return shown.§(constant)ready();
}
