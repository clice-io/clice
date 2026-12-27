import { test } from "@clice/tools/testing";

test(async (t) => {
    const s = await t.start();
    await t.show("initial", s.diagnostics("main.cpp"), { parts: ["tags"] });

    // Edit the body (reusing the cached preamble PCH) to use Unused and stop using Leaf.
    s.edit("main.cpp", {
        replace:
            "    Leaf first;\n    Leaf second;\n    return m.value + first.value + second.value;",
        with: "    Unused u;\n    return m.value + u.value;",
    });
    await t.show("after_body_edit", s.diagnostics("main.cpp"), { parts: ["tags"] });

    // Revert body edit and apply "Add // IWYU pragma: keep" to the last preamble include.
    s.edit("main.cpp", {
        replace: "    Unused u;\n    return m.value + u.value;",
        with: "    Leaf first;\n    Leaf second;\n    return m.value + first.value + second.value;",
    });
    await s.diagnostics("main.cpp");
    await t.show(
        "after_keep",
        s.applyAction(t.at("main.cpp", '#include |"unused.h"'), "Add // IWYU pragma: keep"),
        { parts: ["tags"] },
    );
});
