import path from "node:path";
import { expect } from "vitest";
import { test } from "@clice/tools/testing";

function overlayYaml(virtualDir: string, target: string): string {
    return JSON.stringify(
        {
            version: 0,
            roots: [
                {
                    name: virtualDir,
                    type: "directory",
                    contents: [
                        {
                            name: "public.h",
                            type: "file",
                            "external-contents": target,
                        },
                    ],
                },
            ],
        },
        null,
        2,
    );
}

test("in-place vfs overlay update refreshes definition across edits reopen and restart", async (t) => {
    const virtualDir = path.join(t.root, "virtual");
    t.disk.write("overlay.yaml", overlayYaml(virtualDir, path.join(t.root, "lib1.h")));
    t.disk.database({ "main.cpp": ["-Ivirtual", "-ivfsoverlay", "overlay.yaml"] });

    const s = await t.start();
    s.open("main.cpp");
    await s.indexed();
    expect(await s.errors("main.cpp")).toEqual([]);
    await t.show("before", s.definition(t.at("main.cpp", "return |get()")));

    // Update overlay.yaml in place to point virtual/public.h -> lib2.h.
    const nextMtime = new Date(t.disk.mtime("overlay.yaml").getTime() + 2_000);
    t.disk.write("overlay.yaml", overlayYaml(virtualDir, path.join(t.root, "lib2.h")));
    t.disk.touch("overlay.yaml", nextMtime);
    await s.sync({ poll: true });
    await t.show("after_poll", s.definition(t.at("main.cpp", "return |get()")));

    // Edit body, close and reopen main.cpp: must stay cleanly on lib2.h.
    s.edit("main.cpp", { replace: "return get();", with: "return get() + 0;" });
    await t.show("after_edit", s.definition(t.at("main.cpp", "return |get()")));

    s.close("main.cpp");
    s.open("main.cpp");
    await t.show("after_reopen", s.definition(t.at("main.cpp", "return |get()")));

    // Rewrite overlay.yaml while down, then start a fresh server over the same cache.
    await s.stop();
    const restartMtime = new Date(t.disk.mtime("overlay.yaml").getTime() + 2_000);
    t.disk.write("overlay.yaml", overlayYaml(virtualDir, path.join(t.root, "lib1.h")));
    t.disk.touch("overlay.yaml", restartMtime);

    const s2 = await t.start();
    s2.open("main.cpp");
    await s2.indexed();
    await t.show("after_restart", s2.definition(t.at("main.cpp", "return |get()")));
});
