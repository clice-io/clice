import { answers } from "@clice/tools/testing";

answers(
    { paths: { server: "counterparts read the build and the project index" }, indexing: true },
    async (a) => {
        for (const file of [
            "include/support/error.h",
            "include/support/compiler.h",
            "include/object/error.h",
            "lib/object/error.cpp",
        ]) {
            await a.show(file, a.counterparts(file));
        }
    },
);
