import { expect } from "vitest";
import { generate, type Park, type Serve, test } from "@clice/tools/testing";

// Opening a header more units include than an open moves ahead: the 16
// nearest lead — of those including it directly, the ones in its own
// directory, by path — and the rest wait their turn: the 17th and 18th,
// apps/far.cpp one directory further, deep.cpp through deep.h — in the
// queue's order, by path, with alpha.cpp, which does not include it. The
// background index compiles one unit at a time, and only the open starts
// it; every unit parks where its compile starts, so the order they park in
// is the order they run in.
const ONE_AT_A_TIME = { config: { workers: { background: 1, background_delay_ms: 600_000 } } };

const INCLUDERS = generate.units(18, { include: "common.h" });

const AHEAD = Object.keys(INCLUDERS).slice(0, 16);

const BEHIND = ["alpha.cpp", "apps/far.cpp", "deep.cpp", ...Object.keys(INCLUDERS).slice(16)];

/// Parks every unit's compile; each call lets the compile parked last go
/// on, and names the unit whose compile parks next.
async function turns(s: Serve, units: string[]): Promise<() => Promise<string>> {
    const waiting = new Map<string, Promise<[string, Park]>>();
    for (const unit of units) {
        const park = await s.park("compileUnit", unit, { at: "worker" });
        waiting.set(
            unit,
            park.reached().then(() => [unit, park]),
        );
    }
    let parked: Park | undefined;
    return async () => {
        await parked?.release();
        const [unit, park] = await Promise.race(waiting.values());
        waiting.delete(unit);
        parked = park;
        return unit;
    };
}

test(async (t) => {
    t.disk.write(INCLUDERS);
    const s = await t.start(ONE_AT_A_TIME);
    const next = await turns(s, [...AHEAD, ...BEHIND]);
    s.open("common.h", { pull: false });
    const order: string[] = [];
    while (order.length < AHEAD.length + BEHIND.length) {
        order.push(await next());
    }
    expect(order).toEqual([...AHEAD, ...BEHIND]);
});
