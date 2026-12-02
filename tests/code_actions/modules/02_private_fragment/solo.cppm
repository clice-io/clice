export module solo;

int shadowed = 1;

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

export int §(shadowed)reads() {
    return shadowed;
}

int shadowed = 2;

export extern "C" int c_api();

export extern "C" int §(c_api)c_api() {
    return 3;
}

export struct Opaque;
export void §(opaque)take(Opaque opaque);

export auto §(again)again() {
    return 4;
}

export auto again();
}
