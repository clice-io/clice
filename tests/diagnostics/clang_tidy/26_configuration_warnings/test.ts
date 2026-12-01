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

// Saved with a byte order mark, the .clang-tidy shows its warnings as
// well, at the same places in the text the editor shows.
test("byte order mark", async (t) => {
    t.disk.write(".clang-tidy", `\uFEFF${t.disk.read(".clang-tidy")}`);
    const s = await t.start();
    await t.show("main.cpp", s.diagnostics("main.cpp"));
    await t.show(".clang-tidy", s.pushes(".clang-tidy"));
});

// A file under a .clang-tidy inheriting the root's sees the warnings on the
// root's, where it names the option: not at the word the option cannot
// take, which the nearer file holds too.
test("inherited", async (t) => {
    t.disk.edit(".clang-tidy", {
        replace: "ShortStatementLines: two",
        with: "ShortStatementLines: true",
    });
    const s = await t.start();
    await t.show("sub/nested.cpp", s.diagnostics("sub/nested.cpp"));
    await t.show(".clang-tidy", s.pushes(".clang-tidy"));
    await t.show("sub/.clang-tidy", s.pushes("sub/.clang-tidy"));
});

test("suppressed", async (t) => {
    const s = await t.start({ config: { diagnostics: { suppress: ["clang-tidy-config"] } } });
    await t.show("main.cpp", s.diagnostics("main.cpp"));
    await t.show(".clang-tidy", s.pushes(".clang-tidy"));
});

// Saved without the option, the .clang-tidy keeps the warning about the
// check alone: the other document's warnings, placed in the longer text,
// wait for it to compile again. Saved as it was, it shows both again; every
// push shows on that text.
test("edited", async (t) => {
    const s = await t.start();
    await t.show("main.cpp", s.diagnostics("main.cpp"));
    await t.show("other.cpp", s.diagnostics("other.cpp"));
    const original = t.disk.read(".clang-tidy");
    const written = t.disk.mtime(".clang-tidy").getTime();
    t.disk.edit(".clang-tidy", {
        replace: "CheckOptions:\n  readability-braces-around-statements.ShortStatementLines: two\n",
        with: "",
    });
    t.disk.touch(".clang-tidy", new Date(written + 10_000));
    await s.poll("workspace");
    await t.show("main.cpp without the option", s.diagnostics("main.cpp"));
    await t.show("other.cpp without the option", s.diagnostics("other.cpp"));
    t.disk.write(".clang-tidy", original);
    t.disk.touch(".clang-tidy", new Date(written + 20_000));
    await s.poll("workspace");
    await t.show("main.cpp as it was", s.diagnostics("main.cpp"));
    await t.show(".clang-tidy", s.pushes(".clang-tidy"));
});
