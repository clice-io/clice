import { expect } from "vitest";
import { test } from "@clice/tools/testing";

test("member hosts its headers", async (t) => {
    const s = await t.start();
    // Nothing provides Ctx yet.
    await t.show("alone", s.errors("lib/frag.h"));
    t.disk.write("lib/new.cpp", 'struct Ctx {};\n#include "frag.h"\n');
    await s.diagnostics("lib/new.cpp");
    s.save("lib/new.cpp");
    // The member lends its context to the header.
    expect(await s.errors("lib/frag.h")).toEqual([]);
});

test("host rewritten while header compiles in flight", async (t) => {
    const s = await t.start();
    // Compile the header before the host exists so its recorded inputs do not
    // list the host yet.
    expect(await s.errors("lib/frag.h")).toHaveLength(1);
    const hostText = 'struct Ctx {};\n#include "frag.h"\n';
    t.disk.write("lib/new.cpp", hostText);
    await s.diagnostics("lib/new.cpp");
    s.save("lib/new.cpp", { write: false });
    // Park the self-containment check and the host-context compile. Truncate
    // the host right before synthesis runs, then restore and save it while the
    // compile is in flight.
    const alone = await s.park("compile", "lib/frag.h", { at: "worker" });
    const inHost = await s.park("compile", "lib/frag.h", { at: "worker" });
    const pending = s.errors("lib/frag.h");
    await alone.reached();
    t.disk.write("lib/new.cpp", "");
    await alone.release();
    await inHost.reached();
    t.disk.write("lib/new.cpp", hostText);
    s.save("lib/new.cpp", { write: false });
    await inHost.release();
    expect(await pending).toEqual([]);
    expect(await s.errors("lib/frag.h")).toEqual([]);
});
