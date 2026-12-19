import { answers, test } from "@clice/tools/testing";

answers("completion", async (a) => {
    for (const m of a.markers()) {
        await a.show(m.name, a.completion(m), { parts: ["insert", "edit"] });
    }
});

test("specialization", async (t) => {
    const s = await t.start();
    const snapshot = async (name: string) => {
        const target = t.at("main.cpp", "return snapshot.sub|total;");
        await t.show(name, {
            diagnostics: s.diagnostics("main.cpp"),
            definition: s.definition(target),
            completion: s.completion(target),
            hover: s.hover(target),
            references: s.references(target),
        });
    };
    await snapshot("revised");
    s.edit("main.cpp", {
        replace: "^^Report::revised;",
        with: "^^const Adjustment&;",
    });
    await snapshot("type");
    s.edit("main.cpp", {
        replace: "template<> inline constexpr Info active<Report> = ^^const Adjustment&;",
        with: "",
    });
    await snapshot("original");
    s.edit("main.cpp", {
        replace: "Snapshot<Report, Tag, Invoice>",
        with: "Snapshot<Report, Tag>",
    });
    await snapshot("missing");
    s.edit("main.cpp", {
        replace: "Snapshot<Report, Tag>",
        with: "Snapshot<Report, Tag, Invoice, Adjustment>",
    });
    await snapshot("override");
});

answers(
    "navigation",
    { paths: { server: "clice inspect does not provide definitions" }, indexing: true },
    async (a) => {
        for (const m of a.markers()) {
            await a.show(m.name, a.definition(m));
        }
    },
);

answers(
    "rename",
    { paths: { server: "clice inspect does not rename" }, indexing: true },
    async (a) => {
        await a.show("family", a.rename(a.marker("base_pack"), "Account", { compile: true }));
        await a.show(
            "inherited",
            a.rename(a.marker("inherited_family"), "Funds", { compile: true }),
        );
        await a.show("currency", a.rename(a.marker("currency"), "Unit", { compile: true }));
        await a.show("format", a.rename(a.marker("format"), "Layout", { compile: true }));
        await a.show("amount", a.rename(a.marker("extracted_amount"), "units", { compile: true }));
    },
);
