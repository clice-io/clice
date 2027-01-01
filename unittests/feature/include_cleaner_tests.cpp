module clice;

import :compile.clang_tidy;
import :compile.compilation;
import :compile.include_cleaner;
import :feature.code_actions;
import :feature.diagnostics;
import :feature.include_cleaner;
import :index.indexing;
import :syntax.header_context;
import :syntax.preamble;
import :unittests.utils.temp_dir;
import :unittests.utils.tester;
import :unittests.utils;
import :vfs.file_system;
import :vfs.path;
import :worker.preamble_index;

namespace clice::testing {

namespace {

std::string apply_edits(llvm::StringRef text, llvm::ArrayRef<TextReplacement> edits) {
    std::vector<TextReplacement> sorted(edits.begin(), edits.end());
    ranges::sort(sorted, [](const TextReplacement& a, const TextReplacement& b) {
        return std::tuple(a.range.begin, a.range.end) > std::tuple(b.range.begin, b.range.end);
    });
    std::uint32_t limit = static_cast<std::uint32_t>(text.size());
    std::string out = text.str();
    for(const auto& edit: sorted) {
        ZASSERT(edit.range.begin <= edit.range.end);
        ZASSERT(edit.range.end <= limit);
        out.replace(edit.range.begin, edit.range.length(), edit.text);
        limit = edit.range.begin;
    }
    return out;
}

std::vector<std::string> base_args(llvm::StringRef dir, llvm::StringRef file) {
    return {"clang++",
            "-resource-dir",
            std::string(resource_dir()),
            "-std=c++20",
            "-I",
            dir.str(),
            file.str()};
}

ZEST_SUITE(IncludeCleaner) {

ZEST_CASE(UnusedAndMissingBasic) {
    TempDir dir;
    dir.touch("leaf.h", "#pragma once\nstruct Leaf { int v; };\n");
    dir.touch("mid.h", "#pragma once\n#include \"leaf.h\"\nstruct Mid {};\n");
    dir.touch("unused.h", "#pragma once\nstruct Unused {};\n");

    std::string code =
        "#include \"mid.h\"\n"
        "#include \"unused.h\"\n"
        "Mid m;\n"
        "Leaf a;\n"
        "Leaf b;\n";
    dir.touch("main.cpp", code);
    auto main_path = dir.path("main.cpp");

    CompilationParams cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = base_args(dir.root, main_path),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root)},
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    cp.input.add_focus(main_path, code);
    auto unit = compile(std::move(cp));
    ZASSERT(unit->completed());

    feature::IncludeCleanerConfig config{.unused = true, .missing = true};
    auto results = feature::analyze_includes(*unit, config);

    ZASSERT(results.unused.size() == 1u);
    ZEXPECT(results.unused[0].header == "\"unused.h\"");
    ZEXPECT(llvm::StringRef(code).slice(results.unused[0].range.begin,
                                        results.unused[0].range.end) == "#include \"unused.h\"");

    // Per-symbol first-occurrence deduplication: `Leaf` is used twice, reported once.
    ZASSERT(results.missing.size() == 1u);
    ZEXPECT(results.missing[0].symbol == "Leaf");
    ZEXPECT(results.missing[0].spelling == "\"leaf.h\"");
    ZEXPECT(llvm::StringRef(code).slice(results.missing[0].range.begin,
                                        results.missing[0].range.end) == "Leaf");
    ZEXPECT(results.missing[0].range.begin == code.find("Leaf a;"));

    auto diags = feature::include_cleaner_diagnostics(results);
    ZASSERT(diags.size() == 2u);
    ZEXPECT(diags[0].code == "unused-includes");
    ZEXPECT(diags[0].level == DiagnosticLevel::Warning);
    ZEXPECT(diags[1].code == "missing-includes");
    ZEXPECT(diags[1].level == DiagnosticLevel::Note);

    auto proto_unused = feature::to_protocol(diags[0],
                                             true,
                                             PositionEncoding::UTF8,
                                             main_path,
                                             unit->focus_file().positions(),
                                             [](llvm::StringRef) { return std::nullopt; });
    ZASSERT(proto_unused.tags.has_value());
    ZEXPECT(ranges::contains(*proto_unused.tags, protocol::DiagnosticTag::Unnecessary));
}

ZEST_CASE(PreamblePCHRoundTripAndPragmas) {
    TempDir dir;
    dir.touch("kept_inline.h", "#pragma once\nint kept_inline_sym();\n");
    dir.touch("kept_block.h", "#pragma once\nint kept_block_sym();\n");
    dir.touch("always_kept.h", "#pragma once\n// IWYU pragma: always_keep\nint always_sym();\n");
    dir.touch("non_sc.inc", "int non_sc_var = 0;\n");
    dir.touch("private_detail.h",
              "#pragma once\n// IWYU pragma: private, include \"public_api.h\"\n"
              "struct DetailType {};\n");
    dir.touch("public_api.h", "#pragma once\n#include \"private_detail.h\"\n");
    dir.touch("exported_leaf.h", "#pragma once\nstruct ExportedLeaf {};\n");
    dir.touch("exporter.h", "#pragma once\n#include \"exported_leaf.h\" // IWYU pragma: export\n");
    dir.touch("macro_defs.h", "#pragma once\n#define PREAMBLE_FLAG 1\n");
    dir.touch("unused.h", "#pragma once\nint unused_sym();\n");

    std::string code =
        "#include \"kept_inline.h\" // IWYU pragma: keep\n"
        "// IWYU pragma: begin_keep\n"
        "#include \"kept_block.h\"\n"
        "// IWYU pragma: end_keep\n"
        "#include \"always_kept.h\"\n"
        "#include \"non_sc.inc\"\n"
        "#include \"public_api.h\"\n"
        "#include \"exporter.h\"\n"
        "#include \"macro_defs.h\"\n"
        "#include \"unused.h\"\n"
        "#ifdef PREAMBLE_FLAG\n"
        "#define USING_FLAG 1\n"
        "#endif\n"
        "DetailType dt;\n"
        "ExportedLeaf el;\n";
    dir.touch("main.cpp", code);
    auto main_path = dir.path("main.cpp");
    auto bound = preamble_bound(code);
    auto pch_path = dir.path("main.pch");
    auto idx_path = dir.path("main.pch.idx");

    {
        CompilationParams pch_cp{
            .kind = CompilationKind::Preamble,
            .input = {.arguments = base_args(dir.root, main_path),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root)},
            .output_file = pch_path,
        };
        pch_cp.input.add_remapped_file(main_path, code, bound);
        auto pch_unit = compile(std::move(pch_cp));
        ZASSERT(pch_unit->has_output());
        auto blob = worker::encode_preamble_index(
            pch_unit->focus_file().content(),
            index::build_tu_index(*pch_unit),
            {},
            {},
            {},
            "[]",
            include_cleaner::snapshot(*pch_unit, *pch_unit->include_record()));
        ZASSERT(!static_cast<bool>(fs::write_file(idx_path, as_chars(blob))));
    }

    auto read_idx = worker::open_preamble_index(idx_path);
    ZASSERT(read_idx != nullptr);

    CompilationParams content_cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = base_args(dir.root, main_path),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root),
                  .pch = {pch_path, bound}},
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    content_cp.input.add_focus(main_path, code);
    auto unit = compile(std::move(content_cp));
    ZASSERT(unit->completed());

    feature::IncludeCleanerConfig config{.unused = true, .missing = true};
    auto results = feature::analyze_includes(*unit, config, &read_idx->includes);

    // Only `unused.h` should be flagged: every keep/always_keep/non-self-contained/
    // public_api/exporter/preamble-macro header must be preserved.
    ZASSERT(results.unused.size() == 1u);
    ZEXPECT(results.unused[0].header == "\"unused.h\"");
    ZEXPECT(results.missing.empty());
}

ZEST_CASE(SharedPCHAssociatedHeaderIsolation) {
    TempDir dir;
    dir.touch("foo.h", "#pragma once\nint foo_fn();\n");
    dir.touch("extra.h", "#pragma once\nint extra_fn();\n");

    std::string shared_preamble =
        "#include \"foo.h\"\n"
        "#include \"extra.h\"\n";
    std::string foo_code = shared_preamble + "int x = 1;\n";
    std::string bar_code = shared_preamble + "int y = 2;\n";
    dir.touch("foo.cpp", foo_code);
    dir.touch("bar.cpp", bar_code);

    auto foo_path = dir.path("foo.cpp");
    auto bar_path = dir.path("bar.cpp");
    auto bound = preamble_bound(foo_code);
    auto pch_path = dir.path("shared.pch");
    auto idx_path = dir.path("shared.pch.idx");

    {
        CompilationParams pch_cp{
            .kind = CompilationKind::Preamble,
            .input = {.arguments = base_args(dir.root, foo_path),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root)},
            .output_file = pch_path,
        };
        pch_cp.input.add_remapped_file(foo_path, foo_code, bound);
        auto pch_unit = compile(std::move(pch_cp));
        ZASSERT(pch_unit->has_output());
        auto blob = worker::encode_preamble_index(
            pch_unit->focus_file().content(),
            index::build_tu_index(*pch_unit),
            {},
            {},
            {},
            "[]",
            include_cleaner::snapshot(*pch_unit, *pch_unit->include_record()));
        ZASSERT(!static_cast<bool>(fs::write_file(idx_path, as_chars(blob))));
    }

    auto read_idx = worker::open_preamble_index(idx_path);
    ZASSERT(read_idx != nullptr);

    auto run_for = [&](const std::string& path, const std::string& code) {
        CompilationParams cp{
            .kind = CompilationKind::Content,
            .input = {.arguments = base_args(dir.root, path),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root),
                      .pch = {pch_path, bound}},
            .include_cleaner = include_cleaner::OpenBlocks{},
        };
        cp.input.add_focus(path, code);
        auto unit = compile(std::move(cp));
        ZASSERT(unit->completed());
        return feature::analyze_includes(*unit, {.unused = true}, &read_idx->includes);
    };

    // foo.cpp keeps its associated foo.h; only extra.h is unused.
    auto foo_results = run_for(foo_path, foo_code);
    ZASSERT(foo_results.unused.size() == 1u);
    ZEXPECT(foo_results.unused[0].header == "\"extra.h\"");

    // bar.cpp shares the exact same PCH, yet foo.h is NOT bar.cpp's associated header.
    auto bar_results = run_for(bar_path, bar_code);
    ZASSERT(bar_results.unused.size() == 2u);
    ZEXPECT(bar_results.unused[0].header == "\"foo.h\"");
    ZEXPECT(bar_results.unused[1].header == "\"extra.h\"");
}

ZEST_CASE(ChainedBasePCHPragmas) {
    TempDir dir;
    dir.touch("detail.h",
              "#pragma once\n// IWYU pragma: private, include \"api.h\"\n"
              "struct ApiType {};\n");
    dir.touch("api.h", "#pragma once\n#include \"detail.h\"\n");
    dir.touch("pinned.h", "#pragma once\n// IWYU pragma: always_keep\nint pinned_v();\n");
    dir.touch("base_exported.h", "#pragma once\nstruct BaseExported {};\n");
    dir.touch("base_kept.h", "#pragma once\nint base_kept_v();\n");
    dir.touch("base_pch.h",
              "#pragma once\n"
              "#include \"detail.h\"\n"
              "#include \"pinned.h\"\n"
              "#include \"base_exported.h\" // IWYU pragma: export\n"
              "#include \"base_kept.h\" // IWYU pragma: keep\n");

    auto base_header = dir.path("base_pch.h");
    auto base_pch = dir.path("base_pch.pch");
    auto base_idx = dir.path("base_pch.pch.idx");
    {
        auto args = base_args(dir.root, base_header);
        args.insert(args.begin() + 1, {"-x", "c++-header"});
        CompilationParams cp{
            .kind = CompilationKind::PrecompiledHeader,
            .input = {.arguments = std::move(args),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root)},
            .output_file = base_pch,
        };
        auto unit = compile(std::move(cp));
        ZASSERT(unit->has_output());
        ZASSERT(unit->include_record() != nullptr);
        auto blob = worker::encode_base_pch_index(unit->include_record()->pragmas);
        ZASSERT(!static_cast<bool>(fs::write_file(base_idx, as_chars(blob))));
    }

    auto base_idx_loaded = worker::open_preamble_index(base_idx);
    ZASSERT(base_idx_loaded != nullptr);
    ZEXPECT(!base_idx_loaded->index.loaded());

    std::string code =
        "#include \"base_pch.h\"\n"
        "#include \"pinned.h\"\n"
        "#include \"base_kept.h\"\n"
        "ApiType x;\n"
        "BaseExported be;\n";
    dir.touch("main.cpp", code);
    auto main_path = dir.path("main.cpp");

    CompilationParams cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = base_args(dir.root, main_path),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root),
                  .pch = {base_pch, 0}},
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    cp.input.add_focus(main_path, code);
    auto unit = compile(std::move(cp));
    ZASSERT(unit->completed());

    auto results = feature::analyze_includes(*unit,
                                             {.unused = true, .missing = true},
                                             nullptr,
                                             &base_idx_loaded->includes.pragmas);
    // `pinned.h` has always_keep from base PCH; `base_pch.h` exports `BaseExported`;
    // `base_kept.h`'s file-local `keep` in base_pch.h does NOT leak to consumers;
    // `ApiType` resolves to public `"api.h"`.
    ZASSERT(results.unused.size() == 1u);
    ZEXPECT(results.unused[0].header == "\"base_kept.h\"");
    ZASSERT(results.missing.size() == 1u);
    ZEXPECT(results.missing[0].spelling == "\"api.h\"");
}

ZEST_CASE(MalformedIWYUPragmasNoCrash) {
    TempDir dir;
    dir.touch("a.h",
              "#pragma once\n"
              "// IWYU pragma: end_exports\n"
              "// IWYU pragma: export\n"
              "// IWYU pragma: end_exports\n"
              "int a_sym();\n");
    std::string code =
        "// IWYU pragma: end_keep\n"
        "// IWYU pragma: keep\n"
        "// IWYU pragma: end_keep\n"
        "#include \"a.h\"\n"
        "int v = 0;\n";
    dir.touch("main.cpp", code);
    auto main_path = dir.path("main.cpp");

    CompilationParams cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = base_args(dir.root, main_path),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root)},
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    cp.input.add_focus(main_path, code);
    auto unit = compile(std::move(cp));
    ZASSERT(unit->completed());

    auto results = feature::analyze_includes(*unit, {.unused = true});
    ZEXPECT(results.unused.size() == 1u);
}

ZEST_CASE(AnalyzeAngledIgnoreAndDelimiters) {
    TempDir dir;
    dir.touch("vendor/acme/lib.h", "#pragma once\nstruct Acme {};\n");
    dir.touch("vendor/acme/wrap.h", "#pragma once\n#include <acme/lib.h>\nstruct Wrap {};\n");
    dir.touch("vendor/acme/unused_angled.h", "#pragma once\nint unused_angled();\n");

    std::string code =
        "#include <acme/wrap.h>\n"
        "#include <acme/unused_angled.h>\n"
        "Wrap w;\n"
        "Acme a;\n";
    dir.touch("main.cpp", code);
    auto main_path = dir.path("main.cpp");

    auto args = base_args(dir.root, main_path);
    args.push_back("-isystem");
    args.push_back(dir.path("vendor"));

    CompilationParams cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = std::move(args),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root)},
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    cp.input.add_focus(main_path, code);
    auto unit = compile(std::move(cp));
    ZASSERT(unit->completed());

    // Default analyze_angled = false: non-stdlib angled unused header skipped.
    auto default_res = feature::analyze_includes(*unit, {.unused = true, .missing = true});
    ZEXPECT(default_res.unused.empty());
    ZASSERT(default_res.missing.size() == 1u);
    ZEXPECT(default_res.missing[0].spelling == "<acme/lib.h>");

    // analyze_angled = true catches it; quoted_includes overrides delimiter to "".
    auto strict_res = feature::analyze_includes(
        *unit,
        {.unused = true, .missing = true, .analyze_angled = true, .quoted_includes = {"acme/**"}});
    ZASSERT(strict_res.unused.size() == 1u);
    ZEXPECT(strict_res.unused[0].header == "<acme/unused_angled.h>");
    ZASSERT(strict_res.missing.size() == 1u);
    ZEXPECT(strict_res.missing[0].spelling == "\"acme/lib.h\"");

    // ignore glob filters both unused and missing.
    auto ignored_res = feature::analyze_includes(
        *unit,
        {.unused = true, .missing = true, .analyze_angled = true, .ignore = {"acme/**"}});
    ZEXPECT(ignored_res.unused.empty());
    ZEXPECT(ignored_res.missing.empty());
}

ZEST_CASE(Cpp20ModuleSymbolsSatisfiedAndGMFAnalyzed) {
    TempDir dir;
    dir.touch("used_gmf.h", "#pragma once\nint gmf_used() { return 1; }\n");
    dir.touch("unused_gmf.h", "#pragma once\nint gmf_unused() { return 2; }\n");
    dir.touch("gmf_only.h", "#pragma once\nstruct GmfOnly { int v = 0; };\n");
    dir.touch("gmf_reexported.h", "#pragma once\nstruct GmfReexported { int v = 0; };\n");
    dir.touch("mid_gmf.h", "#pragma once\n#include \"gmf_only.h\"\nstruct MidGmf {};\n");
    std::string mod_code =
        "module;\n"
        "#include \"used_gmf.h\"\n"
        "#include \"unused_gmf.h\"\n"
        "#include \"gmf_only.h\"\n"
        "#include \"gmf_reexported.h\"\n"
        "export module demo;\n"
        "export using ::GmfReexported;\n"
        "export struct Widget { GmfOnly g; int x = gmf_used(); };\n";
    dir.touch("demo.cppm", mod_code);
    auto mod_path = dir.path("demo.cppm");
    auto pcm_path = dir.path("demo.pcm");

    {
        auto args = base_args(dir.root, mod_path);
        args.insert(args.begin() + 1, {"-x", "c++-module"});
        CompilationParams cp{
            .kind = CompilationKind::ModuleInterface,
            .input = {.arguments = std::move(args),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root)},
            .output_file = pcm_path,
        };
        auto unit = compile(std::move(cp));
        ZASSERT(unit->has_output());
    }

    // 1. Consumer importing `demo`: exported Widget and re-exported GmfReexported
    // need no #include, while non-exported GmfOnly still reports missing-includes.
    {
        std::string main_code =
            "#include \"mid_gmf.h\"\n"
            "import demo;\n"
            "MidGmf m;\n"
            "Widget w;\n"
            "GmfReexported r;\n"
            "GmfOnly g;\n";
        dir.touch("main.cpp", main_code);
        auto main_path = dir.path("main.cpp");
        CompilationParams cp{
            .kind = CompilationKind::Content,
            .input = {.arguments = base_args(dir.root, main_path),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root)},
            .include_cleaner = include_cleaner::OpenBlocks{},
        };
        cp.input.pcms.try_emplace("demo", pcm_path);
        cp.input.add_focus(main_path, main_code);
        auto unit = compile(std::move(cp));
        ZASSERT(unit->completed());

        auto results = feature::analyze_includes(*unit, {.unused = true, .missing = true});
        ZEXPECT(results.unused.empty());
        ZASSERT(results.missing.size() == 1u);
        ZEXPECT(results.missing[0].symbol == "GmfOnly");
        ZEXPECT(results.missing[0].spelling == "\"gmf_only.h\"");
    }

    // 2. Module interface itself: unused header in GMF is caught.
    {
        auto args = base_args(dir.root, mod_path);
        args.insert(args.begin() + 1, {"-x", "c++-module"});
        CompilationParams cp{
            .kind = CompilationKind::Content,
            .input = {.arguments = std::move(args),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root)},
            .include_cleaner = include_cleaner::OpenBlocks{},
        };
        cp.input.add_focus(mod_path, mod_code);
        auto unit = compile(std::move(cp));
        ZASSERT(unit->completed());

        auto results = feature::analyze_includes(*unit, {.unused = true, .missing = true});
        ZASSERT(results.unused.size() == 1u);
        ZEXPECT(results.unused[0].header == "\"unused_gmf.h\"");
    }
}

ZEST_CASE(BorrowedHeaderContextSkipped) {
    TempDir dir;
    dir.touch("dep.h", "#pragma once\nstruct Dep {};\n");
    std::string header_code = "Dep d;\n";
    dir.touch("fragment.h", header_code);
    auto header_path = dir.path("fragment.h");

    auto prefix_path = dir.path("__prefix.h");
    auto suffix_path = dir.path("__suffix.h");
    auto args = base_args(dir.root, header_path);
    args.push_back("-include");
    args.push_back(prefix_path);

    CompilationParams cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = std::move(args),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root)},
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    cp.input.add_focus(header_path, header_code);
    cp.input.add_synthesized({
        {.path = prefix_path,
         .content = "#include \"dep.h\"\n",
         .origin = {.source = dir.path("host.cpp")},
         .entry = SynthesizedFile::Entry::Prefix  },
        {.path = suffix_path,
         .content = "\n",
         .origin = {.source = dir.path("host.cpp")},
         .entry = SynthesizedFile::Entry::Appended},
    });
    auto unit = compile(std::move(cp));
    ZASSERT(unit->completed());
    ZASSERT(unit->borrows_context());

    auto results = feature::analyze_includes(*unit, {.unused = true, .missing = true});
    ZEXPECT(results.empty());
}

ZEST_CASE(QuickFixesAndBatchEditsAndBOM) {
    TempDir dir;
    dir.touch("a.h", "#pragma once\nstruct A {};\n");
    dir.touch("b.h", "#pragma once\nstruct B {};\n");
    dir.touch("bundle.h", "#pragma once\n#include \"a.h\"\n#include \"b.h\"\nstruct Bundle {};\n");
    dir.touch("u1.h", "#pragma once\nint u1();\n");
    dir.touch("u2.h", "#pragma once\nint u2();\n");

    std::string text =
        "#include \"bundle.h\"\n"
        "#include \"u1.h\"\n"
        "#include \"u2.h\"\n"
        "Bundle bn;\n"
        "A a;\n"
        "B b;\n";
    std::string with_bom = "\xEF\xBB\xBF" + text;
    dir.touch("main.cpp", with_bom);
    auto main_path = dir.path("main.cpp");

    CompilationParams cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = base_args(dir.root, main_path),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root)},
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    cp.input.add_focus(main_path, with_bom);
    auto unit = compile(std::move(cp));
    ZASSERT(unit->completed());

    auto results = feature::analyze_includes(*unit, {.unused = true, .missing = true});
    ZASSERT(results.unused.size() == 2u);
    ZASSERT(results.missing.size() == 2u);

    // Quick fixes on the first unused include.
    auto u1_pos = results.unused[0].range.begin;
    auto unused_actions = feature::code_actions(*unit, {u1_pos, u1_pos}, {}, &results);
    auto find_action = [&](const auto& list, llvm::StringRef title) {
        return ranges::find_if(list,
                               [&](const feature::CodeAction& a) { return a.title == title; });
    };
    ZASSERT(find_action(unused_actions, "Remove #include \"u1.h\"") != unused_actions.end());
    ZASSERT(find_action(unused_actions, "Add // IWYU pragma: keep") != unused_actions.end());
    auto remove_all = find_action(unused_actions, "Remove all unused includes");
    ZASSERT(remove_all != unused_actions.end());
    auto after_remove = apply_edits(text, remove_all->edits);
    ZEXPECT(!llvm::StringRef(after_remove).contains("u1.h"));
    ZEXPECT(!llvm::StringRef(after_remove).contains("u2.h"));
    ZEXPECT(llvm::StringRef(after_remove).contains("bundle.h"));

    auto fix_all = find_action(unused_actions, "Fix all includes");
    ZASSERT(fix_all != unused_actions.end());
    auto after_fix_all = apply_edits(text, fix_all->edits);
    ZEXPECT(!llvm::StringRef(after_fix_all).contains("u1.h"));
    ZEXPECT(!llvm::StringRef(after_fix_all).contains("u2.h"));
    ZEXPECT(llvm::StringRef(after_fix_all).contains("#include \"a.h\""));
    ZEXPECT(llvm::StringRef(after_fix_all).contains("#include \"b.h\""));

    // Quick fixes on the first missing include.
    auto a_pos = results.missing[0].range.begin;
    auto missing_actions = feature::code_actions(*unit, {a_pos, a_pos}, {}, &results);
    ZASSERT(find_action(missing_actions, "Add #include \"a.h\"") != missing_actions.end());
    ZASSERT(find_action(missing_actions, "Add all missing includes") != missing_actions.end());
    ZASSERT(find_action(missing_actions, "Fix all includes") != missing_actions.end());

    // source.fixAll must NOT include include-cleaner edits (saving must not auto-delete headers).
    auto save_actions =
        feature::code_actions(*unit, {0, 0}, {protocol::CodeActionKind::SourceFixAll}, &results);
    ZEXPECT(save_actions.empty());
}

ZEST_CASE(FixAllInterleavedEdits) {
    TempDir dir;
    dir.touch("u2.h", "#pragma once\nstruct U2 {};\n");
    dir.touch("bundle.h", "#pragma once\n#include \"u2.h\"\nstruct Bundle {};\n");
    dir.touch("u1.h", "#pragma once\nint u1();\n");
    dir.touch("u3.h", "#pragma once\nint u3();\n");

    std::string text =
        "#include \"bundle.h\"\n"
        "#include \"u1.h\"\n"
        "#include \"u3.h\"\n"
        "Bundle b;\n"
        "U2 u;\n";
    dir.touch("main.cpp", text);
    auto main_path = dir.path("main.cpp");

    CompilationParams cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = base_args(dir.root, main_path),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root)},
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    cp.input.add_focus(main_path, text);
    auto unit = compile(std::move(cp));
    ZASSERT(unit->completed());

    auto results = feature::analyze_includes(*unit, {.unused = true, .missing = true});
    ZASSERT(results.unused.size() == 2u);
    ZASSERT(results.missing.size() == 1u);

    auto actions =
        feature::code_actions(*unit,
                              {results.unused[0].range.begin, results.unused[0].range.begin},
                              {},
                              &results);
    auto fix_all = ranges::find_if(actions, [](const feature::CodeAction& a) {
        return a.title == "Fix all includes";
    });
    ZASSERT(fix_all != actions.end());
    // apply_edits asserts strictly non-overlapping edits.
    auto updated = apply_edits(text, fix_all->edits);
    ZEXPECT(updated ==
            "#include \"bundle.h\"\n"
            "#include \"u2.h\"\n"
            "Bundle b;\n"
            "U2 u;\n");
}

ZEST_CASE(TrailingPragmaOnLastPreambleInclude) {
    TempDir dir;
    dir.touch("used.h", "#pragma once\nint used_fn();\n");
    dir.touch("kept_last.h", "#pragma once\nint kept_last();\n");

    for(llvm::StringRef comment:
        {"  // IWYU pragma: keep", "  // IWYU pragma: associated", "  // IWYU pragma: export"}) {
        std::string code =
            "#include \"used.h\"\n"
            "#include \"kept_last.h\"" +
            comment.str() +
            "\n"
            "int run() { return used_fn(); }\n";
        dir.touch("main.cpp", code);
        auto main_path = dir.path("main.cpp");
        auto bound = preamble_bound(code);
        auto pch_path = dir.path("last.pch");
        auto idx_path = dir.path("last.pch.idx");

        {
            CompilationParams pch_cp{
                .kind = CompilationKind::Preamble,
                .input = {.arguments = base_args(dir.root, main_path),
                          .directory = std::string(dir.root),
                          .project_root = std::string(dir.root)},
                .output_file = pch_path,
            };
            pch_cp.input.add_remapped_file(main_path, code, bound);
            auto pch_unit = compile(std::move(pch_cp));
            ZASSERT(pch_unit->has_output());
            auto blob = worker::encode_preamble_index(
                pch_unit->focus_file().content(),
                index::build_tu_index(*pch_unit),
                {},
                {},
                {},
                "[]",
                include_cleaner::snapshot(*pch_unit, *pch_unit->include_record()));
            ZASSERT(!static_cast<bool>(fs::write_file(idx_path, as_chars(blob))));
        }

        auto read_idx = worker::open_preamble_index(idx_path);
        ZASSERT(read_idx != nullptr);

        CompilationParams content_cp{
            .kind = CompilationKind::Content,
            .input = {.arguments = base_args(dir.root, main_path),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root),
                      .pch = {pch_path, bound}},
            .include_cleaner = include_cleaner::OpenBlocks{},
        };
        content_cp.input.add_focus(main_path, code);
        auto unit = compile(std::move(content_cp));
        ZASSERT(unit->completed());

        auto results = feature::analyze_includes(*unit, {.unused = true}, &read_idx->includes);
        ZEXPECT(results.unused.empty());
    }
}

ZEST_CASE(KeepFixTrailingCommentAndContinuedInclude) {
    TempDir dir;
    dir.touch("u1.h", "#pragma once\nint u1();\n");
    dir.touch("u2.h", "#pragma once\nint u2();\n");

    std::string text =
        "#include \"u1.h\" // explanation\n"
        "#include \\\n"
        "  \"u2.h\"\n"
        "int v = 0;\n";
    dir.touch("main.cpp", text);
    auto main_path = dir.path("main.cpp");

    auto analyze_text = [&](llvm::StringRef src) {
        CompilationParams cp{
            .kind = CompilationKind::Content,
            .input = {.arguments = base_args(dir.root, main_path),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root)},
            .include_cleaner = include_cleaner::OpenBlocks{},
        };
        cp.input.add_focus(main_path, src);
        auto unit = compile(std::move(cp));
        ZASSERT(unit->completed());
        ZASSERT(collect_errors(*unit).empty());
        return feature::analyze_includes(*unit, {.unused = true});
    };

    auto initial = analyze_text(text);
    ZASSERT(initial.unused.size() == 2u);

    // 1. Applying both keep edits keeps both headers cleanly and compiles with 0 warnings.
    auto after_keep = apply_edits(text, {initial.unused[0].keep_edit, initial.unused[1].keep_edit});
    ZEXPECT(llvm::StringRef(after_keep)
                .contains("#include \"u1.h\" /* IWYU pragma: keep */ // explanation"));
    ZEXPECT(
        llvm::StringRef(after_keep)
            .contains(
                "// IWYU pragma: begin_keep\n#include \\\n  \"u2.h\"\n// IWYU pragma: end_keep\n"));
    ZEXPECT(analyze_text(after_keep).unused.empty());

    // 2. Removing the continued include deletes both physical lines cleanly.
    auto after_remove = apply_edits(text,
                                    {
                                        {initial.unused[1].remove_range, ""}
    });
    ZEXPECT(after_remove == "#include \"u1.h\" // explanation\nint v = 0;\n");
    ZEXPECT(analyze_text(after_remove).unused.size() == 1u);
}

ZEST_CASE(ExportStackExitFileAndStrayPragmas) {
    TempDir dir;
    dir.touch("sub1.h",
              "#pragma once\n"
              "// IWYU pragma: begin_exports\n"
              "// IWYU pragma: export\n"
              "struct Sub1 {};\n");
    dir.touch("sub2.h", "#pragma once\nstruct Sub2 {};\n");
    dir.touch("umbrella.h",
              "#pragma once\n"
              "// IWYU pragma: begin_exports\n"
              "#include \"sub1.h\"\n"
              "#include \"sub2.h\"\n"
              "// IWYU pragma: end_exports\n");
    dir.touch("kept.h", "#pragma once\nint kept();\n");
    dir.touch("after_block.h", "#pragma once\nint after_block();\n");

    std::string text =
        "#include \"umbrella.h\"\n"
        "// IWYU pragma: begin_keep\n"
        "#include \"kept.h\"\n"
        "// IWYU pragma: keep\n"
        "// IWYU pragma: end_keep\n"
        "#include \"after_block.h\"\n"
        "Sub2 s;\n";
    dir.touch("main.cpp", text);
    auto main_path = dir.path("main.cpp");

    CompilationParams cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = base_args(dir.root, main_path),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root)},
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    cp.input.add_focus(main_path, text);
    auto unit = compile(std::move(cp));
    ZASSERT(unit->completed());

    auto results = feature::analyze_includes(*unit, {.unused = true, .missing = true});
    // sub2.h must still be exported by umbrella.h despite sub1.h's unclosed export pragma,
    // and end_keep must close begin_keep past the stray `// IWYU pragma: keep` so after_block.h is
    // flagged.
    ZEXPECT(results.missing.empty());
    ZASSERT(results.unused.size() == 1u);
    ZEXPECT(results.unused[0].header == "\"after_block.h\"");
}

ZEST_CASE(TidyAndIncludeCleanerNoUAF) {
    TempDir dir;
    dir.touch("ret.h", "#pragma once\n#define RET_INT int\n");
    dir.touch("unused.h", "#pragma once\nint unused_fn();\n");

    std::string text =
        "#include \"ret.h\"\n"
        "#include \"unused.h\"\n"
        "RET_INT compute(int x) { return x + 1; }\n";
    dir.touch("main.cpp", text);
    auto main_path = dir.path("main.cpp");

    tidy::TidyParams tidy_params;
    tidy_params.checks = "-*,modernize-use-trailing-return-type";

    CompilationParams cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = base_args(dir.root, main_path),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root)},
        .tidy = std::move(tidy_params),
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    cp.input.add_focus(main_path, text);
    auto unit = compile(std::move(cp));
    ZASSERT(unit->completed());

    auto results = feature::analyze_includes(*unit, {.unused = true});
    ZASSERT(results.unused.size() == 1u);
    ZEXPECT(results.unused[0].header == "\"unused.h\"");
}

ZEST_CASE(RemovePreservesLeadingBlockComment) {
    TempDir dir;
    dir.touch("unused.h", "#pragma once\nint unused_fn();\n");

    std::string text =
        "/* explanation\n"
        " */ #include \"unused.h\"\n"
        "int x = 0;\n";
    dir.touch("main.cpp", text);
    auto main_path = dir.path("main.cpp");

    auto compile_text = [&](llvm::StringRef src) {
        CompilationParams cp{
            .kind = CompilationKind::Content,
            .input = {.arguments = base_args(dir.root, main_path),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root)},
            .include_cleaner = include_cleaner::OpenBlocks{},
        };
        cp.input.add_focus(main_path, src);
        auto unit = compile(std::move(cp));
        ZASSERT(unit->completed());
        ZASSERT(collect_errors(*unit).empty());
        return unit;
    };

    auto unit = compile_text(text);
    auto results = feature::analyze_includes(*unit, {.unused = true});
    ZASSERT(results.unused.size() == 1u);

    auto after_remove = apply_edits(text,
                                    {
                                        {results.unused[0].remove_range, ""}
    });
    ZEXPECT(after_remove == "/* explanation\n */ \nint x = 0;\n");
    compile_text(after_remove);
}

ZEST_CASE(OpenIWYUBlocksCrossPreambleBoundary) {
    TempDir dir;
    dir.touch("first.h", "#pragma once\nint first_sym();\n");
    dir.touch("second.h", "#pragma once\nint second_sym();\n");
    dir.touch("after.h", "#pragma once\nint after_sym();\n");

    for(auto [begin_pragma, end_pragma]: std::array<std::pair<llvm::StringRef, llvm::StringRef>, 2>{
            {{"// IWYU pragma: begin_keep", "// IWYU pragma: end_keep"},
             {"// IWYU pragma: begin_exports", "// IWYU pragma: end_exports"}}
    }) {
        std::string code = begin_pragma.str() +
                           "\n"
                           "#include \"first.h\"\n"
                           "int boundary = 0;\n"
                           "#include \"second.h\"\n" +
                           end_pragma.str() +
                           "\n"
                           "#include \"after.h\"\n";
        dir.touch("main.cpp", code);
        auto main_path = dir.path("main.cpp");
        auto bound = preamble_bound(code);
        auto pch_path = dir.path("block.pch");
        auto idx_path = dir.path("block.pch.idx");

        {
            CompilationParams pch_cp{
                .kind = CompilationKind::Preamble,
                .input = {.arguments = base_args(dir.root, main_path),
                          .directory = std::string(dir.root),
                          .project_root = std::string(dir.root)},
                .output_file = pch_path,
            };
            pch_cp.input.add_remapped_file(main_path, code, bound);
            auto pch_unit = compile(std::move(pch_cp));
            ZASSERT(pch_unit->has_output());
            auto blob = worker::encode_preamble_index(
                pch_unit->focus_file().content(),
                index::build_tu_index(*pch_unit),
                {},
                {},
                {},
                "[]",
                include_cleaner::snapshot(*pch_unit, *pch_unit->include_record()));
            ZASSERT(!static_cast<bool>(fs::write_file(idx_path, as_chars(blob))));
        }

        auto read_idx = worker::open_preamble_index(idx_path);
        ZASSERT(read_idx != nullptr);

        CompilationParams content_cp{
            .kind = CompilationKind::Content,
            .input = {.arguments = base_args(dir.root, main_path),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root),
                      .pch = {pch_path, bound}},
            .include_cleaner = read_idx->includes.open_blocks,
        };
        content_cp.input.add_focus(main_path, code);
        auto unit = compile(std::move(content_cp));
        ZASSERT(unit->completed());

        auto results = feature::analyze_includes(*unit, {.unused = true}, &read_idx->includes);
        ZASSERT(results.unused.size() == 1u);
        ZEXPECT(results.unused[0].header == "\"after.h\"");
    }
}

ZEST_CASE(AddAllMissingInModuleWithoutGMF) {
    TempDir dir;
    dir.touch("a.h", "#pragma once\nstruct A { int v = 1; };\n");
    dir.touch("b.h", "#pragma once\nstruct B { int v = 2; };\n");
    dir.touch("common.h", "#pragma once\n#include \"a.h\"\n#include \"b.h\"\n");

    std::string text =
        "export module user;\n"
        "#include \"common.h\"\n"
        "export A a;\n"
        "export B b;\n";
    dir.touch("user.cppm", text);
    auto mod_path = dir.path("user.cppm");

    auto compile_mod = [&](llvm::StringRef src) {
        auto args = base_args(dir.root, mod_path);
        args.insert(args.begin() + 1, {"-x", "c++-module"});
        CompilationParams cp{
            .kind = CompilationKind::Content,
            .input = {.arguments = std::move(args),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root)},
            .include_cleaner = include_cleaner::OpenBlocks{},
        };
        cp.input.add_focus(mod_path, src);
        auto unit = compile(std::move(cp));
        ZASSERT(unit->completed());
        ZASSERT(collect_errors(*unit).empty());
        return unit;
    };

    auto unit = compile_mod(text);
    auto results = feature::analyze_includes(*unit, {.missing = true});
    ZASSERT(results.missing.size() == 2u);

    auto pos = results.missing[0].range.begin;
    auto actions = feature::code_actions(*unit, {pos, pos}, {}, &results);
    auto add_all = ranges::find_if(actions, [](const feature::CodeAction& a) {
        return a.title == "Add all missing includes";
    });
    ZASSERT(add_all != actions.end());
    auto updated = apply_edits(text, add_all->edits);
    ZEXPECT(llvm::StringRef(updated).count("module;\n") == 1u);
    ZEXPECT(llvm::StringRef(updated).contains("#include \"a.h\""));
    ZEXPECT(llvm::StringRef(updated).contains("#include \"b.h\""));
    auto fixed = compile_mod(updated);
    ZEXPECT(feature::analyze_includes(*fixed, {.missing = true}).missing.empty());
}

ZEST_CASE(PreambleMacroExpandsLaterHeaderMacro) {
    TempDir dir;
    dir.touch("m.h", "#pragma once\n#define HEADER_MACRO 42\n");
    dir.touch("wrap.h", "#pragma once\n#include \"m.h\"\n");

    // 1. Direct include after `#define` in preamble: expanding `USE_M()` in the
    // body must keep `"m.h"` used even though `USE_M` is spelled in PreambleFileID.
    {
        std::string code =
            "#define USE_M() HEADER_MACRO\n"
            "#include \"m.h\"\n"
            "int f() { return USE_M(); }\n";
        dir.touch("direct.cpp", code);
        auto path = dir.path("direct.cpp");
        auto bound = preamble_bound(code);
        auto pch_path = dir.path("direct.pch");
        auto idx_path = dir.path("direct.pch.idx");

        {
            CompilationParams pch_cp{
                .kind = CompilationKind::Preamble,
                .input = {.arguments = base_args(dir.root, path),
                          .directory = std::string(dir.root),
                          .project_root = std::string(dir.root)},
                .output_file = pch_path,
            };
            pch_cp.input.add_remapped_file(path, code, bound);
            auto pch_unit = compile(std::move(pch_cp));
            ZASSERT(pch_unit->has_output());
            auto blob = worker::encode_preamble_index(
                pch_unit->focus_file().content(),
                index::build_tu_index(*pch_unit),
                {},
                {},
                {},
                "[]",
                include_cleaner::snapshot(*pch_unit, *pch_unit->include_record()));
            ZASSERT(!static_cast<bool>(fs::write_file(idx_path, as_chars(blob))));
        }

        auto read_idx = worker::open_preamble_index(idx_path);
        ZASSERT(read_idx != nullptr);

        CompilationParams content_cp{
            .kind = CompilationKind::Content,
            .input = {.arguments = base_args(dir.root, path),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root),
                      .pch = {pch_path, bound}},
            .include_cleaner = read_idx->includes.open_blocks,
        };
        content_cp.input.add_focus(path, code);
        auto unit = compile(std::move(content_cp));
        ZASSERT(unit->completed());

        auto results = feature::analyze_includes(*unit,
                                                 {.unused = true, .missing = true},
                                                 &read_idx->includes);
        ZEXPECT(results.unused.empty());
        ZEXPECT(results.missing.empty());
    }

    // 2. Transitive include via `wrap.h`: expanding `USE_M()` in the body must
    // report `HEADER_MACRO` as missing `"m.h"`.
    {
        std::string code =
            "#define USE_M() HEADER_MACRO\n"
            "#include \"wrap.h\"\n"
            "int f() { return USE_M(); }\n";
        dir.touch("trans.cpp", code);
        auto path = dir.path("trans.cpp");
        auto bound = preamble_bound(code);
        auto pch_path = dir.path("trans.pch");
        auto idx_path = dir.path("trans.pch.idx");

        {
            CompilationParams pch_cp{
                .kind = CompilationKind::Preamble,
                .input = {.arguments = base_args(dir.root, path),
                          .directory = std::string(dir.root),
                          .project_root = std::string(dir.root)},
                .output_file = pch_path,
            };
            pch_cp.input.add_remapped_file(path, code, bound);
            auto pch_unit = compile(std::move(pch_cp));
            ZASSERT(pch_unit->has_output());
            auto blob = worker::encode_preamble_index(
                pch_unit->focus_file().content(),
                index::build_tu_index(*pch_unit),
                {},
                {},
                {},
                "[]",
                include_cleaner::snapshot(*pch_unit, *pch_unit->include_record()));
            ZASSERT(!static_cast<bool>(fs::write_file(idx_path, as_chars(blob))));
        }

        auto read_idx = worker::open_preamble_index(idx_path);
        ZASSERT(read_idx != nullptr);

        CompilationParams content_cp{
            .kind = CompilationKind::Content,
            .input = {.arguments = base_args(dir.root, path),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root),
                      .pch = {pch_path, bound}},
            .include_cleaner = read_idx->includes.open_blocks,
        };
        content_cp.input.add_focus(path, code);
        auto unit = compile(std::move(content_cp));
        ZASSERT(unit->completed());

        auto results = feature::analyze_includes(*unit,
                                                 {.unused = true, .missing = true},
                                                 &read_idx->includes);
        ZASSERT(results.missing.size() == 1u);
        ZEXPECT(results.missing[0].symbol == "HEADER_MACRO");
        ZEXPECT(results.missing[0].spelling == "\"m.h\"");
    }
}

ZEST_CASE(FatalErrorSkipsAnalysis) {
    TempDir dir;
    dir.touch("used.h", "#pragma once\nstruct Used { int v = 1; };\n");
    std::string code =
        "#include \"used.h\"\n"
        "int bad = missing_name;\n"
        "Used u;\n";
    dir.touch("main.cpp", code);
    auto path = dir.path("main.cpp");

    auto args = base_args(dir.root, path);
    args.insert(args.begin() + 1, "-Wfatal-errors");
    CompilationParams cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = std::move(args),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root)},
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    cp.input.add_focus(path, code);
    auto unit = compile(std::move(cp));
    ZASSERT(unit->completed());
    ZASSERT(unit->fatal_error());

    auto results = feature::analyze_includes(*unit, {.unused = true, .missing = true});
    ZEXPECT(results.empty());
}

ZEST_CASE(RefusedBasePCHIgnoresStalePragmas) {
    TempDir dir;
    dir.touch("dep.h",
              "#pragma once\n"
              "#if KEEP_DEP\n"
              "// IWYU pragma: always_keep\n"
              "#endif\n"
              "struct Dep {};\n");
    dir.touch("base_pch.h", "#pragma once\n#include \"dep.h\"\n");

    auto base_header = dir.path("base_pch.h");
    auto base_pch = dir.path("base_pch.pch");
    auto base_idx = dir.path("base_pch.pch.idx");
    {
        auto args = base_args(dir.root, base_header);
        args.insert(args.begin() + 1, {"-x", "c++-header", "-DKEEP_DEP=1"});
        CompilationParams cp{
            .kind = CompilationKind::PrecompiledHeader,
            .input = {.arguments = std::move(args),
                      .directory = std::string(dir.root),
                      .project_root = std::string(dir.root)},
            .output_file = base_pch,
        };
        auto unit = compile(std::move(cp));
        ZASSERT(unit->has_output());
        ZASSERT(unit->include_record() != nullptr);
        auto blob = worker::encode_base_pch_index(unit->include_record()->pragmas);
        ZASSERT(!static_cast<bool>(fs::write_file(base_idx, as_chars(blob))));
    }

    auto base_idx_loaded = worker::open_preamble_index(base_idx);
    ZASSERT(base_idx_loaded != nullptr);

    std::string code =
        "#include \"dep.h\"\n"
        "int x = 1;\n";
    dir.touch("main.cpp", code);
    auto main_path = dir.path("main.cpp");

    auto args = base_args(dir.root, main_path);
    args.insert(args.begin() + 1, {"-DKEEP_DEP=0", "-include", base_header});
    CompilationParams cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = std::move(args),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root),
                  .pch = {base_pch, 0}},
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    cp.input.add_focus(main_path, code);
    auto unit = compile(std::move(cp));
    ZASSERT(unit->completed());
    ZEXPECT(!unit->used_pch());

    auto results = feature::analyze_includes(*unit,
                                             {.unused = true},
                                             nullptr,
                                             &base_idx_loaded->includes.pragmas);
    ZASSERT(results.unused.size() == 1u);
    ZEXPECT(results.unused[0].header == "\"dep.h\"");
}

ZEST_CASE(RepeatedMacroFragmentKeepsBothProviders) {
    TempDir dir;
    dir.touch("def.inc", "#define M 1\n");
    dir.touch("a.h", "#pragma once\n#include \"def.inc\"\n");
    dir.touch("b.h", "#pragma once\n#include \"def.inc\"\n");

    std::string code =
        "#include \"a.h\"\n"
        "int x = M;\n"
        "#undef M\n"
        "#include \"b.h\"\n"
        "int y = M;\n";
    dir.touch("main.cpp", code);
    auto path = dir.path("main.cpp");

    CompilationParams cp{
        .kind = CompilationKind::Content,
        .input = {.arguments = base_args(dir.root, path),
                  .directory = std::string(dir.root),
                  .project_root = std::string(dir.root)},
        .include_cleaner = include_cleaner::OpenBlocks{},
    };
    cp.input.add_focus(path, code);
    auto unit = compile(std::move(cp));
    ZASSERT(unit->completed());

    auto results = feature::analyze_includes(*unit, {.unused = true});
    ZEXPECT(results.unused.empty());
}

};  // ZEST_SUITE(IncludeCleaner)

}  // namespace
}  // namespace clice::testing
