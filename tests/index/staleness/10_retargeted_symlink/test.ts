import { expect } from "vitest";
import { test } from "@clice/tools/testing";

test("retargeted header symlink updates definition across edits reopen and restart", async (t) => {
    t.disk.symlink("virtual/public.h", "lib1.h");
    t.disk.database({ "main.cpp": ["-Ivirtual"] });

    const s = await t.start();
    s.open("main.cpp");
    await s.indexed();
    expect(await s.errors("main.cpp")).toEqual([]);
    await t.show("before", s.definition(t.at("main.cpp", "return |get()")));

    // Retarget virtual/public.h -> lib2.h without touching compile_commands.json.
    t.disk.rm("virtual/public.h");
    t.disk.symlink("virtual/public.h", "lib2.h");
    await s.sync({ poll: true });
    await t.show("after_poll", s.definition(t.at("main.cpp", "return |get()")));

    // Editing the body must not resurrect lib1.h or return duplicates.
    s.edit("main.cpp", { replace: "return get();", with: "return get() + 0;" });
    await t.show("after_edit", s.definition(t.at("main.cpp", "return |get()")));

    // Closing and reopening main.cpp must keep serving lib2.h, never stale lib1.h.
    s.close("main.cpp");
    s.open("main.cpp");
    await t.show("after_reopen", s.definition(t.at("main.cpp", "return |get()")));

    // Retarget to an equal-byte target (lib3.h) while the server is down,
    // then start a fresh server over the same persisted cache.
    await s.stop();
    t.disk.rm("virtual/public.h");
    t.disk.symlink("virtual/public.h", "lib3.h");

    const s2 = await t.start();
    s2.open("main.cpp");
    await s2.indexed();
    await t.show("after_restart_equal_bytes", s2.definition(t.at("main.cpp", "return |get()")));
});

test("retargeted directory symlink updates definition", async (t) => {
    t.disk.linkDirectory("virtual", "dir1");
    t.disk.database({ "main.cpp": ["-Ivirtual"] });

    const s = await t.start();
    s.open("main.cpp");
    await s.indexed();
    await t.show("dir1", s.definition(t.at("main.cpp", "return |get()")));

    t.disk.linkDirectory("virtual", "dir2");
    await s.sync({ poll: true });
    await t.show("dir2", s.definition(t.at("main.cpp", "return |get()")));
});
