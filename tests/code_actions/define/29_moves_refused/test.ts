import { answers } from "@clice/tools/testing";

// A body stays in the header when moving it would not compile or would find
// other names: one deducing a lambda's type, a redefinition that deduces
// its return type or gives default arguments or attributes, a body calling
// `helper`, of which main.cpp declares another overload, or `pick` or
// `picked`, which the header overloads further on, `picked` found through a
// using-directive, one reading `hidden`, which a namespace
// searched first declares further on, a function an earlier declaration
// makes inline, one of an inline namespace, which a definition at file
// scope would not define, one written across a conditional's branches or
// one opened in its head, one reading `level`, a macro further on, one
// deducing a type that names `secret` or `Later`, declared further on, or
// that a friend declaration keeps undeduced, one a macro marks `override`,
// one holding a literal spanning lines, which reindenting would change, one
// a conditional holds, which other configurations compile without, one
// defining a macro, which would be defined elsewhere then. A class of an inline namespace is
// defined only where its namespace is open, beside a class of its name. A
// function-try-block moves whole, a comment before the body stays with the
// head, and a function a friend declaration alone declared keeps a
// declaration. On a constructor initializer, nothing is offered for the
// constructor. clice inspect has no host to send any body to.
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
