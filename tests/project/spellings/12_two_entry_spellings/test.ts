import { expect } from "vitest";
import { test } from "@clice/tools/testing";

test("clice command renders each entry with its own spelling", async (t) => {
    t.disk.symlink("link/a.cc", "real/a.cc");
    const root = t.root.replaceAll("\\", "/");
    t.disk.write(
        "compile_commands.json",
        JSON.stringify([
            {
                directory: root,
                file: `${root}/link/a.cc`,
                arguments: [
                    `${root}/missing-cc`,
                    "-std=c++20",
                    "-fsyntax-only",
                    `${root}/link/a.cc`,
                ],
            },
            {
                directory: root,
                file: `${root}/real/a.cc`,
                arguments: [
                    `${root}/missing-cc`,
                    "-std=c++20",
                    "-fsyntax-only",
                    `${root}/real/a.cc`,
                ],
            },
        ]),
    );
    await t.cli("command real/a.cc --json");
});

test("opening real or link selects its own entry", async (t) => {
    t.disk.symlink("link/a.cc", "real/a.cc");
    t.disk.database({ "link/a.cc": [], "real/a.cc": [] });
    const s = await t.start();
    // Background indexing indexes the first entry (link/a.cc); opening
    // real/a.cc afterwards must still compile under real/a.cc, not serve the
    // link/a.cc disk shard.
    await s.indexed();
    s.open("real/a.cc");
    await t.show("real context", s.currentContext("real/a.cc"));
    await t.show("real hover", s.hover(t.at("real/a.cc", "constexpr int |pick")));
    expect(await s.errors("real/a.cc")).toEqual([]);

    s.close("real/a.cc");
    s.open("link/a.cc");
    await t.show("link context", s.currentContext("link/a.cc"));
    await t.show("link which", s.hover(t.at("link/a.cc", "= |WHICH")));
    await t.show("link links", s.documentLinks("link/a.cc"));
    expect(await s.errors("link/a.cc")).toEqual([]);
});

test("switching spelling context with unsaved edits and restart", async (t) => {
    t.disk.symlink("link/a.cc", "real/a.cc");
    t.disk.database({ "link/a.cc": [], "real/a.cc": [] });
    const s = await t.start();
    s.open("real/a.cc");
    const listed = await s.contexts("real/a.cc");
    await t.show("contexts", s.contexts("real/a.cc"));

    const linkEntry = listed.contexts.find((c) => c.label === "link/a.cc");
    expect(linkEntry?.commandHash).toBeTruthy();
    expect(
        (
            await s.switchContext("real/a.cc", "real/a.cc", {
                commandHash: linkEntry?.commandHash ?? "",
                epoch: listed.epoch,
            })
        ).success,
    ).toBe(true);
    await t.show("switched context", s.currentContext("real/a.cc"));
    await t.show("switched hover", s.hover(t.at("real/a.cc", "constexpr int |pick")));

    // Unsaved edits in both the preamble and the body must be served under the
    // switched entry's spelling (link/a.cc) in preamble PCH and stateful parse.
    s.edit("real/a.cc", {
        before: '#include "macros.h"',
        insert: "#define EXTRA_PREAMBLE 10\n",
    });
    s.edit("real/a.cc", {
        replace: "constexpr int pick = WHICH;",
        with: "constexpr int pick = WHICH + EXTRA_PREAMBLE;",
    });
    expect(await s.errors("real/a.cc")).toEqual([]);
    await t.show("edited hover", s.hover(t.at("real/a.cc", "constexpr int |pick")));

    // The choice survives a restart, and reset returns to the opened path.
    await s.stop();
    const s2 = await t.start();
    s2.open("real/a.cc");
    await t.show("after restart", s2.currentContext("real/a.cc"));
    await t.show("after restart hover", s2.hover(t.at("real/a.cc", "constexpr int |pick")));
    expect((await s2.resetContext("real/a.cc")).success).toBe(true);
    await t.show("after reset", s2.currentContext("real/a.cc"));
    await t.show("after reset hover", s2.hover(t.at("real/a.cc", "constexpr int |pick")));
});

test("database reload changing only spelling recompiles open document", async (t) => {
    t.disk.symlink("link/a.cc", "real/a.cc");
    t.disk.database({ "link/a.cc": [] });
    const s = await t.start();
    s.open("real/a.cc");
    s.open("common.h");
    expect(await s.errors("real/a.cc")).toEqual([]);
    expect(await s.errors("common.h")).toEqual([]);
    await t.show("before reload", s.hover(t.at("real/a.cc", "constexpr int |pick")));
    await t.show("before reload links", s.documentLinks("real/a.cc"));
    await t.show("before reload common", s.hover(t.at("common.h", "constexpr int |common_which")));

    t.disk.database({ "real/a.cc": [] });
    expect(await s.poll("cdb", { force: true })).toBe(1);
    expect(await s.errors("real/a.cc")).toEqual([]);
    expect(await s.errors("common.h")).toEqual([]);
    await s.indexed();
    await t.show("after reload", s.hover(t.at("real/a.cc", "constexpr int |pick")));
    await t.show("after reload links", s.documentLinks("real/a.cc"));
    await t.show("after reload common", s.hover(t.at("common.h", "constexpr int |common_which")));
});

test("readonly auto compiles non-first entry and follows reload", async (t) => {
    t.disk.symlink("link/a.cc", "real/a.cc");
    t.disk.database({ "link/a.cc": [], "real/a.cc": [] });
    const s = await t.start({ config: { rules: [{ readonly: "auto" }] } });
    await s.indexed();
    // Opening without pulling diagnostics must still compile real/a.cc instead
    // of serving entry 0's (link/a.cc's) disk shard.
    s.open("real/a.cc", { pull: false });
    await t.show("auto real hover", s.hover(t.at("real/a.cc", "constexpr int |pick")));

    // Starting with real/a.cc first leaves it non-compiling under readonly=auto;
    // reloading with link/a.cc first must promote it to compiling rather than
    // serving link/a.cc's updated disk shard.
    await s.stop();
    t.disk.database({ "real/a.cc": [] });
    const s2 = await t.start({ config: { rules: [{ readonly: "auto" }] } });
    await s2.indexed();
    s2.open("real/a.cc", { pull: false });
    await t.show("before move links", s2.documentLinks("real/a.cc"));

    t.disk.database({ "link/a.cc": [], "real/a.cc": [] });
    expect(await s2.poll("cdb", { force: true })).toBe(1);
    await s2.indexed();
    await t.show("after move hover", s2.hover(t.at("real/a.cc", "constexpr int |pick")));
    await t.show("after move links", s2.documentLinks("real/a.cc"));
});

test("clice inspect matches preferred spelling including relative dotdot", async (t) => {
    t.disk.symlink("link/a.cc", "real/a.cc");
    t.disk.database({ "link/a.cc": [], "real/a.cc": [] });
    await t.cli("inspect document-links real/a.cc");
    await t.cli("inspect document-links ../real/a.cc", { cwd: "link" });
    await t.cli("inspect document-links link/a.cc");
});

test("path-scoped rules follow selected host spelling", async (t) => {
    t.disk.symlink("link/a.cc", "real/a.cc");
    t.disk.write(
        "common.h",
        "#ifdef ONLY_LINK\nconstexpr int link_bonus = 100;\n#else\nconstexpr int link_bonus = 0;\n#endif\nconstexpr int common_which = WHICH + link_bonus;\n",
    );
    t.disk.database({ "link/a.cc": [], "real/a.cc": [] });
    const s = await t.start({
        config: { rules: [{ patterns: ["link/**"], append: ["-DONLY_LINK=1"] }] },
    });
    s.open("common.h");
    expect(await s.errors("common.h")).toEqual([]);
    await t.show("rule link hover", s.hover(t.at("common.h", "constexpr int |common_which")));

    const listed = await s.contexts("common.h");
    const realHost = listed.contexts.find((c) => c.label.startsWith("real/a.cc"));
    expect(realHost?.commandHash).toBeTruthy();
    expect(
        (
            await s.switchContext("common.h", "real/a.cc", {
                commandHash: realHost?.commandHash ?? "",
                epoch: listed.epoch,
            })
        ).success,
    ).toBe(true);
    expect(await s.errors("common.h")).toEqual([]);
    await t.show("rule real hover", s.hover(t.at("common.h", "constexpr int |common_which")));
});

test("header only included by second spelling finds host automatically", async (t) => {
    t.disk.symlink("link/a.cc", "real/a.cc");
    t.disk.database({ "link/a.cc": [], "real/a.cc": [] });
    const s = await t.start();
    s.open("real/macros.h");
    await t.show("real macros context", s.currentContext("real/macros.h"));
    await t.show("real macros hosts", s.contexts("real/macros.h"));

    s.open("common.h");
    expect(await s.errors("common.h")).toEqual([]);
    await t.show("common hover in link", s.hover(t.at("common.h", "constexpr int |common_which")));
    const commonContexts = await s.contexts("common.h");
    await t.show("common contexts", s.contexts("common.h"));
    const realHost = commonContexts.contexts.find((c) => c.label === "real/a.cc");
    expect(realHost?.commandHash).toBeTruthy();
    expect(
        (
            await s.switchContext("common.h", "real/a.cc", {
                commandHash: realHost?.commandHash ?? "",
                epoch: commonContexts.epoch,
            })
        ).success,
    ).toBe(true);
    await t.show("common hover in real", s.hover(t.at("common.h", "constexpr int |common_which")));
});
