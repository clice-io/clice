import { test } from "@clice/tools/testing";

// Neither the database nor the toolchain provides the standard library's
// module: the error says to check both.
test("database without std", async (t) => {
    t.disk.database({ "main.cpp": ["-nostdinc", "-nostdinc++"] });
    const s = await t.start();
    await t.show("errors", s.errors("main.cpp"));
});

// With no database and no toolchain std module manifest, the guessed command
// is part of the explanation.
test("no database", async (t) => {
    const s = await t.start({ config: { rules: [{ append: ["-nostdinc", "-nostdinc++"] }] } });
    await t.show("diagnostics", s.diagnostics("main.cpp"));
});
