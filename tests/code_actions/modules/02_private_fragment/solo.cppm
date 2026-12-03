export module solo;

namespace solo {
export int §(declared)declared();

export int §(defined)defined() {
    return 1;
}

export int redeclared();

export int §(redeclared)redeclared() {
    return 2;
}

export struct Holder {
    struct §(impl)Impl;
    Impl* impl = nullptr;
};
}
