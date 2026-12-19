import { expect } from "vitest";
import { test } from "@clice/tools/testing";

const PULL = { textDocument: { diagnostic: {} } };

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
    const s = await t.start({ capabilities: PULL });
    // Compile the header before the host exists so its recorded inputs do not
    // list the host yet.
    expect(await s.errors("lib/frag.h")).toHaveLength(1);
    const hostText = 'struct Ctx {};\n#include "frag.h"\n';
    t.disk.write("lib/new.cpp", hostText);
    await s.diagnostics("lib/new.cpp");
    s.save("lib/new.cpp", { write: false });
    // Truncate the host after the self-containment check so the host loses its
    // include edge and the header falls back to a borrowed command; restoring
    // and saving the host while that compile is in flight must still invalidate
    // the header and recompile it in the host's context.
    const alone = await s.park("compile", "lib/frag.h", { at: "worker" });
    const fallback = await s.park("compile", "lib/frag.h", { at: "worker" });
    const pending = s.errors("lib/frag.h");
    await alone.reached();
    t.disk.write("lib/new.cpp", "");
    await alone.release();
    await fallback.reached();
    t.disk.write("lib/new.cpp", hostText);
    s.save("lib/new.cpp", { write: false });
    await fallback.release();
    expect(await pending).toEqual([]);
    expect(await s.errors("lib/frag.h")).toEqual([]);
});

test("host updated while header compiles in its context", async (t) => {
    const s = await t.start({ capabilities: PULL });
    // Leave the header uncompiled until its first host compile is in flight:
    // with no prior `DocumentCompile`, saving the host mid-compile does not
    // invalidate through `follow()` or `entry.inputs`, so `commit()` must
    // detect the moved host input, invalidate the node, and retry.
    s.open("lib/frag.h", { pull: false });
    s.edit("lib/frag.h", { text: "Ctx use(); Extra more();\n" });
    t.disk.write("lib/new.cpp", 'struct Ctx {};\n#include "frag.h"\n');
    await s.diagnostics("lib/new.cpp");
    s.save("lib/new.cpp", { write: false });
    const alone = await s.park("compile", "lib/frag.h", { at: "worker" });
    const inHost = await s.park("compile", "lib/frag.h", { at: "worker" });
    const pending = s.errors("lib/frag.h");
    await alone.reached();
    await alone.release();
    await inHost.reached();
    t.disk.write("lib/new.cpp", 'struct Ctx {};\nstruct Extra {};\n#include "frag.h"\n');
    s.save("lib/new.cpp", { write: false });
    await inHost.release();
    expect(await pending).toEqual([]);
    expect(await s.errors("lib/frag.h")).toEqual([]);
});

test("host fixes tie during self-containment comparison", async (t) => {
    const s = await t.start({ capabilities: PULL });
    s.open("lib/frag.h", { pull: false });
    t.disk.write("lib/new.cpp", '#include "frag.h"\n');
    await s.diagnostics("lib/new.cpp");
    s.save("lib/new.cpp", { write: false });
    // First host compile ties the alone error count (1 == 1) and loops to
    // recompile alone; updating the host while that compile is in flight
    // invalidates the self-containment inputs and must retry under the host.
    const alone = await s.park("compile", "lib/frag.h", { at: "worker" });
    const inHost = await s.park("compile", "lib/frag.h", { at: "worker" });
    const pending = s.errors("lib/frag.h");
    await alone.reached();
    await alone.release();
    await inHost.reached();
    t.disk.write("lib/new.cpp", 'struct Ctx {};\n#include "frag.h"\n');
    s.save("lib/new.cpp", { write: false });
    await inHost.release();
    expect(await pending).toEqual([]);
    expect(await s.errors("lib/frag.h")).toEqual([]);
});
