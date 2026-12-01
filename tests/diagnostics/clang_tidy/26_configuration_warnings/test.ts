import { test } from "@clice/tools/testing";

// clang-tidy's warnings about the .clang-tidy, a deprecated check and an
// option value it cannot read, show on the .clang-tidy at the names they
// are about, once for every open file reading it, and go with the last.
test("on the configuration", async (t) => {
    const s = await t.start();
    await t.show("main.cpp", s.diagnostics("main.cpp"));
    await t.show("other.cpp", s.diagnostics("other.cpp"));
    await t.show("both open", s.pushes(".clang-tidy"));
    s.close("main.cpp");
    await t.show("one open", s.pushes(".clang-tidy"));
    s.close("other.cpp");
    await t.show("none open", s.pushes(".clang-tidy"));
});

test("suppressed", async (t) => {
    const s = await t.start({ config: { diagnostics: { suppress: ["clang-tidy-config"] } } });
    await t.show("main.cpp", s.diagnostics("main.cpp"));
    await t.show(".clang-tidy", s.pushes(".clang-tidy"));
});

// The .clang-tidy gives the option a number: the warning about its value
// goes, the other stays.
test("edited", async (t) => {
    const s = await t.start();
    await t.show("before", s.diagnostics("main.cpp"));
    const written = t.disk.mtime(".clang-tidy");
    t.disk.edit(".clang-tidy", {
        replace: "ShortStatementLines: two",
        with: "ShortStatementLines: 2",
    });
    t.disk.touch(".clang-tidy", new Date(written.getTime() + 10_000));
    await s.poll("workspace");
    await t.show("after", s.diagnostics("main.cpp"));
    await t.show(".clang-tidy", s.pushes(".clang-tidy"));
});
