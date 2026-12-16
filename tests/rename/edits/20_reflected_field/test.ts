import { answers } from "@clice/tools/testing";

answers({ paths: { server: "clice inspect does not rename" }, indexing: true }, async (a) => {
    await a.show("selection", {
        field: a.definition(a.marker("splice")),
        operand: a.definition(a.marker("operand")),
        call: a.definition(a.marker("call_splice")),
        readOperand: a.definition(a.marker("read_operand")),
        entity: a.definition(a.marker("entity")),
        records: a.definition(a.marker("records_splice")),
        load: a.definition(a.marker("load_splice")),
        memberPointer: a.definition(a.marker("member_pointer")),
        pointer: a.definition(a.marker("pointer_splice")),
        pointerOperand: a.definition(a.marker("pointer_operand")),
        pointerOwner: a.definition(a.marker("pointer_owner")),
        pointerTable: a.definition(a.marker("pointer_table")),
        enumMember: a.definition(a.marker("enum_member")),
        latestField: a.definition(a.marker("latest_splice")),
        latest: a.definition(a.marker("latest")),
        selected: a.definition(a.marker("selected")),
        indices: a.definition(a.marker("indices")),
        enumSplice: a.definition(a.marker("enum_splice")),
        deduced: a.definition(a.marker("deduced")),
        record: a.definition(a.marker("type_splice")),
        base: a.definition(a.marker("base_splice")),
        inherited: a.definition(a.marker("inherited")),
        baseSelector: a.definition(a.marker("base_selector")),
        initialized: a.definition(a.marker("initialized")),
        derived: a.subtypes(a.marker("inherited")),
        constraint: a.definition(a.marker("column_value")),
        column: a.definition(a.marker("column_template")),
        rows: a.definition(a.marker("rows")),
        layout: a.definition(a.marker("layout")),
        layoutSplice: a.definition(a.marker("layout_splice")),
        keyType: a.definition(a.marker("key_type")),
        extent: a.definition(a.marker("extent")),
        aliasTarget: a.definition(a.marker("alias_target")),
        aliasSelector: a.definition(a.marker("alias_selector")),
        usingTarget: a.definition(a.marker("using_target")),
        usingSelector: a.definition(a.marker("using_selector")),
        scopeSelector: a.definition(a.marker("scope_selector")),
        policyRows: a.definition(a.marker("policy_rows")),
        rootSelector: a.definition(a.marker("root_selector")),
        qualifiedScope: a.definition(a.marker("qualified_scope")),
        qualifiedSelector: a.definition(a.marker("qualified_selector")),
        reflectedScope: a.definition(a.marker("reflected_scope")),
        reflectedPolicy: a.definition(a.marker("reflected_policy")),
        reflectedName: a.definition(a.marker("reflected_name")),
        width: a.definition(a.marker("width")),
        bytesSplice: a.definition(a.marker("bytes_splice")),
        keyWidth: a.definition(a.marker("key_width_splice")),
        writer: a.definition(a.marker("writer")),
        writerSplice: a.definition(a.marker("writer_splice")),
        store: a.definition(a.marker("store")),
        storedKey: a.definition(a.marker("stored_key")),
        valueArgument: a.definition(a.marker("value_argument")),
        indexArgument: a.definition(a.marker("index_argument")),
        columnScope: a.definition(a.marker("column_scope")),
        storage: a.definition(a.marker("storage_splice")),
        generatedRecord: a.definition(a.marker("generated_record")),
        declarations: a.declaration(a.marker("generated_record")),
        generatedField: a.definition(a.marker("generated_field")),
        generatedType: a.typeDefinition(a.marker("generated_field")),
        generatedSplice: a.definition(a.marker("generated_splice")),
        subscript: a.definition(a.marker("operator_splice")),
        capacity: a.definition(a.marker("capacity_splice")),
        table: a.definition(a.marker("table")),
        references: a.references(a.marker("field")),
    });
    await a.show("dependent", a.hover(a.marker("dependent")));
    await a.show("specialization", a.hover(a.marker("specialization")));
    await a.show("reflectedRows", a.hover(a.marker("reflected_rows")));
    await a.show("writerValue", a.hover(a.marker("writer_value")));
    await a.show("widthValue", a.hover(a.marker("width_value")));
    await a.show("subscript", a.hover(a.marker("operator_reflection")));
    await a.show("call", a.signatureHelp(a.marker("default_invoice")));
    await a.show(
        "policy",
        a.codeActions(a.marker("directive"), {
            only: ["refactor.rewrite.usingDeclarations", "refactor.rewrite.removeUsingNamespace"],
            compile: true,
        }),
    );
    await a.show(
        "selector",
        a.rename(a.marker("qualified_selector"), "selected_policy", { compile: true }),
    );
    await a.show("alias", a.rename(a.marker("config_alias"), "Source", { compile: true }));
    await a.show("rename", a.rename(a.marker("field"), "order_id", { compile: true }));
});
