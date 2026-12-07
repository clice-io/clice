import { test } from "@clice/tools/testing";

// node.h instantiates Box<Expr<int>>::make, which needs Expr complete, and
// the compiler instantiates it at the end of node.cpp, past expr.h; expr.h
// includes node.h before it defines Expr, so no includer's text before
// node.h defines it, and the header's compile ends where node.h does.
test(async (t) => {
    const s = await t.start();
    for (const file of ["node.cpp", "node.h"]) {
        await t.show(file, s.diagnostics(file));
    }
});
