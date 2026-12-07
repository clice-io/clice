import { expect } from "vitest";
import { type Park, type Serve, test } from "@clice/tools/testing";

// Opening parser.h on a cold index, as an editor does when the server
// starts, indexes first its counterpart, lib/parse/parser.cpp, which
// reaches it only through internal.h and is found with no index; then the
// units including it: lib/parse/tokens.cpp, in a directory named as the
// header's, before examples/demo/demo.cpp, as near in the directory tree
// and first by path. The background index compiles one unit at a time, and
// only the open starts it; every unit parks where its compile starts, so
// the order they park in is the order they run in.
const ONE_AT_A_TIME = { config: { workers: { background: 1, background_delay_ms: 600_000 } } };

const ORDER = ["lib/parse/parser.cpp", "lib/parse/tokens.cpp", "examples/demo/demo.cpp"];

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
    const next = await turns(s, ORDER);
    s.open("include/app/parse/parser.h", { pull: false });
    const order: string[] = [];
    while (order.length < ORDER.length) {
        order.push(await next());
    }
    expect(order).toEqual(ORDER);
});
