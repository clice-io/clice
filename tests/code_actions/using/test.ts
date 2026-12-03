import { answers } from "@clice/tools/testing";

const KINDS = [
    "refactor.rewrite.usingDeclarations",
    "refactor.rewrite.removeUsingNamespace",
    "refactor.rewrite.addUsing",
    "refactor.rewrite.dropQualifiers",
];

answers(async (a) => {
    for (const m of a.markers()) {
        await a.show(m.name, a.codeActions(m, { only: KINDS, compile: true }));
    }
});
