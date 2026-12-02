import { expect } from "vitest";
import { type Serve, test } from "@clice/tools/testing";

// Opening widget.h moves what reading it needs to the front of the queue,
// which would index the sources by path: its counterpart, then the unit
// including it, then the unit including panel.h, which includes it. The
// background index compiles one unit at a time, and only the open starts
// it; each unit parks where its compile starts, so what was indexed by
// then is what came before it.
const ONE_AT_A_TIME = { config: { workers: { background: 1, background_delay_ms: 600_000 } } };

/// The units the background index compiled so far, by path.
async function indexed(s: Serve): Promise<string[]> {
    const { files } = await s.counts();
    return Object.keys(files)
        .filter((file) => (files[file]?.index ?? 0) > 0)
        .sort();
}

test(async (t) => {
    const s = await t.start(ONE_AT_A_TIME);
    const button = await s.park("compileUnit", "src/button.cpp", { at: "worker" });
    const panel = await s.park("compileUnit", "src/panel.cpp", { at: "worker" });
    const others = await Promise.all(
        ["src/alpha.cpp", "src/beta.cpp"].map((file) =>
            s.park("compileUnit", file, { at: "worker" }),
        ),
    );
    s.open("include/widget.h", { pull: false });
    await button.reached();
    expect(await indexed(s)).toEqual(["src/widget.cpp"]);
    await button.release();
    await panel.reached();
    expect(await indexed(s)).toEqual(["src/button.cpp", "src/widget.cpp"]);
    // panel.cpp went out once widget.cpp's run had ended, its index merged.
    await t.show("definition", s.definition(t.marker("area")));
    await panel.release();
    await Promise.race(others.map((park) => park.reached()));
    expect(await indexed(s)).toEqual(["src/button.cpp", "src/panel.cpp", "src/widget.cpp"]);
    for (const park of others) {
        await park.release();
    }
});
