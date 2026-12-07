import { answers } from "@clice/tools/testing";

// Explicit instantiation definitions after extern template declarations of
// partial specializations, and cross-file forward-declared templates with
// dependent bases.
answers(
    { paths: { server: "navigation reads open documents and the index" }, indexing: true },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(m.name, {
                type_hierarchy: a.typeHierarchy(m),
                supertypes: a.supertypes(m),
                subtypes: a.subtypes(m),
            });
        }
    },
);
