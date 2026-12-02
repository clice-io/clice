// A module with a private module fragment may have no other unit, so this
// one is ill-formed with no diagnostic required: moving the definitions
// out of the fragment, one after another, is how it gets well-formed.

export module foo;

export int declared();
export int uses_helper();

module :private;

int §(defined)declared() {
    return 1;
}

int helper() {
    return 2;
}

int §(uses_helper)uses_helper() {
    return helper();
}
