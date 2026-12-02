import { expect } from "vitest";
import { type Park, type Serve, test } from "@clice/tools/testing";

// Opening widget.h moves what reading it needs to the front of the queue,
// which would index the sources by path: its counterpart, then the unit
// including it, then the unit including panel.h, which includes it. The
// background index compiles one unit at a time, and only the open starts
// it; every unit parks where its compile starts, so the order they park in
// is the order they run in.
const ONE_AT_A_TIME = { config: { workers: { background: 1, background_delay_ms: 600_000 } } };

const UNITS = [
    "src/alpha.cpp",
    "src/beta.cpp",
    "src/button.cpp",
    "src/panel.cpp",
    "src/widget.cpp",
];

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
    const s = await t.start(ONE_AT_A_TIME);
    const next = await turns(s, UNITS);
    s.open("include/widget.h", { pull: false });
    expect(await next()).toBe("src/widget.cpp");
    expect(await next()).toBe("src/button.cpp");
    expect(await next()).toBe("src/panel.cpp");
    // panel.cpp went out once widget.cpp's run had ended, its index merged;
    // the rest of the queue waits behind it. widget.h has no preamble, so
    // reading it builds no precompiled header, which would ask the parked
    // compile to stop for its worker.
    await t.show("definition", s.definition(t.marker("area")));
    expect([await next(), await next()].sort()).toEqual(["src/alpha.cpp", "src/beta.cpp"]);
});
