export module reexported;

int use() {
    return lib::§(reexported)lib_function(2);
}
