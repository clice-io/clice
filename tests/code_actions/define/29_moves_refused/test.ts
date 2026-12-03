import { answers } from "@clice/tools/testing";

// A body stays in the header when moving it would not compile: one deducing
// a lambda's type, a redefinition that deduces its return type or gives
// default arguments, a function an earlier declaration makes inline, one of
// an inline namespace, which a definition at file scope would not define,
// one a conditional holds or one a preprocessor directive is written in. A
// class of an inline namespace is defined only where its namespace is open,
// beside a class of its name. A function-try-block moves whole, a comment
// before the body stays with the head, and a function a friend declaration
// alone declared keeps a declaration. On a constructor initializer, nothing
// is offered for the constructor. clice inspect has no host to send any
// body to.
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
