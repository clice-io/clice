import { answers } from "@clice/tools/testing";

answers("completion", async (a) => {
    for (const m of a.markers()) {
        await a.show(m.name, a.completion(m), { parts: ["insert", "edit"] });
    }
});

answers(
    "navigation",
    { paths: { server: "clice inspect does not provide definitions" }, indexing: true },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(m.name, a.definition(m));
        }
    },
);
