import { answers } from "@clice/tools/testing";

// Overload bundles stay deprecated only when every overload in the bundle is
// deprecated, and pick the higher-ranked (or non-deprecated on a tie)
// overload's documentation regardless of declaration or PCH visit order.
answers(async (a) => {
    for (const m of a.markers()) {
        await a.show(m.name, a.completion(m), { parts: ["documentation"] });
    }
});
