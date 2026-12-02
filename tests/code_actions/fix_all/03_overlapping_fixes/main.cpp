// modernize-use-using rewrites the whole typedef, and the naming check
// renames the name inside it: the second, computed without the first,
// waits for the next run.

typedef int §(alias)count_type;
count_type total = 0;
