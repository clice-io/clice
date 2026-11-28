import * as path from "node:path";
import { expect } from "vitest";
import { test } from "@clice/tools/testing";

// The user's file sets where the PCHs and PCMs go, relative to the project
// root as the project's own file would, and the size of the PCHs; the
// project's file the size of the PCMs. Both apply, each from its file.
test(async (t) => {
    const env = { XDG_CONFIG_HOME: path.join(t.root, "user") };
    const s = await t.start({ env });
    expect(await s.errors("main.cpp")).toEqual([]);
    expect(t.disk.list("pre/*/*/pch/*.pch")).toHaveLength(1);
    await t.cli("inspect config", { env });
});
