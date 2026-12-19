import { answers } from "@clice/tools/testing";

answers({ paths: { server: "clice inspect does not rename" }, indexing: true }, async (a) => {
    for (const marker of a.markers()) {
        await a.show(marker.name, a.definition(marker));
    }
    await a.show("rename", a.rename(a.marker("cents"), "amount", { compile: true }));
    await a.show("generatedRename", a.rename(a.marker("generated"), "total", { compile: true }));
    await a.show("rawRename", a.rename(a.marker("raw_name"), "tax", { compile: true }));
    await a.show("prefixRename", a.rename(a.marker("prefix_use"), "count", { compile: true }));
    await a.show("stagesRename", a.rename(a.marker("stages"), "Transforms", { compile: true }));
});
