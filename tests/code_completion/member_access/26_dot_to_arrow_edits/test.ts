import { answers, type AnswersContext } from "@clice/tools/testing";

// Contiguous `.` -> `->` edits fold into the main textEdit with `.name`
// filterText (preserving InsertReplaceEdit, snippets, overloaded bundles and
// smart-pointer `.`/`->` identity and ranking), while spaced or multiline `.`
// stays in additionalTextEdits.

async function items(a: AnswersContext): Promise<void> {
    for (const m of a.markers()) {
        await a.show(m.name, a.completion(m), { parts: ["insert", "filter", "edit", "edits"] });
    }
}

answers(items);
