import { test } from "@clice/tools/testing";

const UNCONVERTED = "The command stays a driver command";

// Warning options stay, also those flang has spellings of.
test("clang warnings", { errors: [UNCONVERTED] }, async (t) => {
    await t.cli("command convert -- missing-clang++ -Wall -Wextra -Wconversion main.cpp");
    await t.cli("command convert -- missing-clang-cl /W4 -Wextra /c main.cpp");
});

// The warnings clang does not know leave, whichever compiler's command
// writes them: GCC's own, a newer clang's, also passed on to clang or its
// cc1. Those it knows stay, in every form clang reads.
test("unknown warnings", { errors: [UNCONVERTED] }, async (t) => {
    await t.cli(
        "command convert -- missing-g++ -Wall -Wlogical-op -Wno-useless-cast -Werror=duplicated-cond -Wformat=2 -Wno-error=unused-variable -Werror -Wfatal-errors main.cpp",
    );
    await t.cli(
        "command convert -- missing-clang++ -Werror -Wno-stringop-overread -Wno-error=unsafe-buffer-usage-main-argv -Xclang -Wno-clice-future-group -Wno-error=unused-variable main.cpp",
    );
    await t.cli(
        "command convert -- missing-clang-cl /W4 /clang:-Wno-clice-future-group /clang:-Wno-unused-variable /c main.cpp",
    );
});

// The warnings GCC, cl and nvcc make errors stay warnings: clang warns of
// what they do not, which their builds never show as errors.
test("errors of other compilers", { errors: [UNCONVERTED] }, async (t) => {
    await t.cli("command convert -- missing-g++ -Wall -Werror -Werror=shadow main.cpp");
    await t.cli("command convert -- cl-missing /W4 /WX main.cpp");
    await t.cli("command convert -- nvcc-missing -ccbin g++ -Xcompiler -Werror -c main.cpp");
});
