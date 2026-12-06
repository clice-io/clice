import { answers } from "@clice/tools/testing";

answers(
    {
        paths: { server: "import completion reads the server's module map" },
        config: { code_completion: { std_modules: false } },
    },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(m.name, a.completion(m), { parts: ["insert", "documentation"] });
        }
    },
);
