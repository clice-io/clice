struct CBuffer {
    int len;
    int* __attribute__((counted_by(§(counted)len))) data;
};
