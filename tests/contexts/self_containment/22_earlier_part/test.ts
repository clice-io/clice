import { expect } from "vitest";
import { test } from "@clice/tools/testing";

// a.cpp uses a name b.cpp declares, which unity.cpp includes before it: a.cpp
// alone reads nothing of b.cpp, yet whether it compiles alone or in
// unity.cpp's context rests on b.cpp too.

test("declared later", async (t) => {
    t.disk.write("b.cpp", "int other_limit = 4;\n");
    const s = await t.start();
    // A tie before any compile in the context: a.cpp compiles alone.
    await t.show("tied", s.diagnostics("a.cpp"));
    expect((await s.stats()).synthesizedContexts).toBe(0);
    s.open("b.cpp", { pull: false });
    s.edit("b.cpp", { replace: "int other_limit = 4;", with: "int limit = 4;" });
    s.save("b.cpp");
    await t.show("declared", s.diagnostics("a.cpp"));
    expect((await s.stats()).synthesizedContexts).toBe(1);
});

// Typed into, a.cpp compiles under the result the check stored.
test("declared after typing", async (t) => {
    t.disk.write("b.cpp", "int other_limit = 4;\n");
    const s = await t.start();
    await t.show("tied", s.diagnostics("a.cpp"));
    s.edit("a.cpp", { after: "* 2; }\n", insert: "\n" });
    await t.show("typed", s.diagnostics("a.cpp"));
    expect((await s.stats()).synthesizedContexts).toBe(0);
    s.open("b.cpp", { pull: false });
    s.edit("b.cpp", { replace: "int other_limit = 4;", with: "int limit = 4;" });
    s.save("b.cpp");
    await t.show("declared", s.diagnostics("a.cpp"));
    expect((await s.stats()).synthesizedContexts).toBe(1);
});

test("tie keeps context", async (t) => {
    const s = await t.start();
    expect(await s.errors("a.cpp")).toEqual([]);
    expect((await s.stats()).synthesizedContexts).toBe(1);
    s.open("b.cpp", { pull: false });
    s.edit("b.cpp", { replace: "int limit = 4;", with: "int other_limit = 4;" });
    s.save("b.cpp");
    await t.show("tied", s.diagnostics("a.cpp"));
    expect((await s.stats()).synthesizedContexts).toBe(1);
    s.edit("b.cpp", { replace: "int other_limit = 4;", with: "int limit = 4;" });
    s.save("b.cpp");
    expect(await s.errors("a.cpp")).toEqual([]);
});
