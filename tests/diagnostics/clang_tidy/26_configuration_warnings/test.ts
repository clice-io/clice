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

// Saved without the option, the .clang-tidy keeps the warning about the
// check alone: the other document's warnings, compiled under the longer
// text, wait for it to compile again. Saved with the option at a value
// the check reads, it shows the same.
test("edited", async (t) => {
    const s = await t.start();
    await t.show("main.cpp", s.diagnostics("main.cpp"));
    await t.show("other.cpp", s.diagnostics("other.cpp"));
    const written = t.disk.mtime(".clang-tidy").getTime();
    const option = "CheckOptions:\n  readability-braces-around-statements.ShortStatementLines: ";
    t.disk.edit(".clang-tidy", { replace: `${option}two\n`, with: "" });
    t.disk.touch(".clang-tidy", new Date(written + 10_000));
    await s.poll("workspace");
    await t.show("main.cpp without the option", s.diagnostics("main.cpp"));
    await t.show("other.cpp without the option", s.diagnostics("other.cpp"));
    t.disk.edit(".clang-tidy", {
        replace: 'braces-around-statements"\n',
        with: `braces-around-statements"\n${option}2\n`,
    });
    t.disk.touch(".clang-tidy", new Date(written + 20_000));
    await s.poll("workspace");
    await t.show("main.cpp with the option", s.diagnostics("main.cpp"));
    await t.show(".clang-tidy", s.pushes(".clang-tidy"));
});
