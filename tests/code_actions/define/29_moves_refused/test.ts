import { answers } from "@clice/tools/testing";

// A body stays in the header when moving it would not compile or would call
// another function: one deducing a lambda's type, a redefinition that
// deduces its return type or gives default arguments, a body calling
// `helper`, of which main.cpp declares another overload, a function an
// earlier declaration makes inline. A function-try-block moves whole, a
// comment before the body stays with the head, and a function a friend
// declaration alone declared keeps a declaration. On a constructor
// initializer, nothing is offered for the constructor. clice inspect has no
// host to send any body to.
answers(
    {
        indexing: true,
        paths: { separate: "the host source and the index exist on the server alone" },
    },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(
                m.name,
                a.codeActions(m, { only: ["refactor.rewrite.define"], compile: true }),
            );
        }
    },
);
