import { expect } from "vitest";
import { test } from "@clice/tools/testing";

const PULL = {
    textDocument: { diagnostic: {}, publishDiagnostics: { relatedInformation: true } },
    workspace: { diagnostics: { refreshSupport: true } },
};
const REFRESH = "workspace/diagnostic/refresh";

// A.h uses u8 from B.h; initially includes.h has #include "A.h" commented out,
// so A.h compiles with no host. Uncommenting and saving includes.h gives A.h
// its host and must refresh diagnostics for the already-open A.h.

test("pull diagnostics", async (t) => {
    const s = await t.start({ capabilities: PULL });
    await t.show("before", s.diagnostics("A.h"));
    s.open("includes.h", { pull: false });
    const refreshes = await s.serverRequests(REFRESH);
    s.edit("includes.h", { replace: '// #include "A.h"', with: '#include "A.h"' });
    s.save("includes.h");
    expect(await s.serverRequests(REFRESH)).toBe(refreshes + 1);
    await t.show("after", s.diagnostics("A.h"));
});

test("push diagnostics", async (t) => {
    const s = await t.start();
    s.open("A.h");
    await t.show("before", s.pushes("A.h"));
    s.open("includes.h");
    s.edit("includes.h", { replace: '// #include "A.h"', with: '#include "A.h"' });
    s.save("includes.h");
    await t.show("after", s.pushes("A.h"));
});

test("include added mid-compile", async (t) => {
    const s = await t.start({ capabilities: PULL });
    const park = await s.park("compile", "A.h", { at: "worker" });
    const pulled = s.diagnostics("A.h");
    await park.reached();
    s.open("includes.h", { pull: false });
    s.edit("includes.h", { replace: '// #include "A.h"', with: '#include "A.h"' });
    s.save("includes.h");
    await park.release();
    await t.show("after", pulled);
});

// Background indexing reveals the new host when an earlier header enables
// the branch that includes A.h.
test("conditional include enabled", async (t) => {
    t.disk.write("config.h", "#define ENABLE_A 0\n");
    t.disk.write(
        "includes.h",
        '#include "config.h"\n#include "B.h"\n#if ENABLE_A\n#include "A.h"\n#endif\n',
    );
    const s = await t.start({ capabilities: PULL });
    await s.indexed();
    await t.show("before", s.diagnostics("A.h"));
    s.open("config.h", { pull: false });
    const refreshes = await s.serverRequests(REFRESH);
    s.edit("config.h", { replace: "#define ENABLE_A 0", with: "#define ENABLE_A 1" });
    s.save("config.h");
    await s.indexed();
    expect(await s.serverRequests(REFRESH)).toBe(refreshes + 1);
    await t.show("after", s.diagnostics("A.h"));
});
