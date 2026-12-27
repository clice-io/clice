import { answers, type AnswersContext } from "@clice/tools/testing";

// Through a generic lambda's call, a stage of a pipeline and several
// instantiations, which share a name only when each reaches it through the
// same operator, and a dependent object that resolves to a pointer in a
// template nothing instantiates.

async function items(a: AnswersContext): Promise<void> {
    for (const m of a.markers()) {
        await a.show(m.name, a.completion(m), { parts: ["insert", "edit", "edits"] });
    }
}

answers("default", items);
answers("configured", { config: { code_completion: { dot_to_arrow: false } } }, items);
