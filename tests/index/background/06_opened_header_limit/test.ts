import { expect } from "vitest";
import { generate, type Serve, test } from "@clice/tools/testing";

// Opening a header more units include than an open moves ahead: the 16
// nearest lead — of those including it directly, the ones in its own
// directory, by path — and the rest wait their turn: the 17th and 18th,
// apps/far.cpp one directory further, deep.cpp through deep.h. The
// background index compiles one unit at a time, and only the open starts
// it; the first unit left behind parks where its compile starts.
const ONE_AT_A_TIME = { config: { workers: { background: 1, background_delay_ms: 600_000 } } };

const UNITS = generate.units(18, { include: "common.h" });

const INCLUDERS = Object.keys(UNITS);

/// The units the background index compiled so far, by path.
async function indexed(s: Serve): Promise<string[]> {
    const { files } = await s.counts();
    return Object.keys(files)
        .filter((file) => (files[file]?.index ?? 0) > 0)
        .sort();
}

test(async (t) => {
    t.disk.write(UNITS);
    const s = await t.start(ONE_AT_A_TIME);
    const behind = await Promise.all(
        [...INCLUDERS.slice(16), "apps/far.cpp", "deep.cpp", "alpha.cpp"].map((file) =>
            s.park("compileUnit", file, { at: "worker" }),
        ),
    );
    s.open("common.h", { pull: false });
    await Promise.race(behind.map((park) => park.reached()));
    expect(await indexed(s)).toEqual(INCLUDERS.slice(0, 16));
    for (const park of behind) {
        await park.release();
    }
});
