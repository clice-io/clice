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
});
