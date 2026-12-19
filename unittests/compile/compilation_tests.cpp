module;

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <signal.h>
#endif

module clice;

import :command.database;
import :command.table;
import :command.toolchain;
import :compile.compilation;
import :syntax.header_context;
import :syntax.preamble;
import :unittests.utils.cdb_helper;
import :unittests.utils.temp_dir;
import :unittests.utils.tester;
import :unittests.utils;
import :vfs.path;

namespace clice::testing {

namespace {

/// What LLVM's signal handling takes over as it is set up: SIGUSR1, its
/// info signal, which nothing else in the process handles, or Windows'
/// unhandled exception filter.
std::uintptr_t llvm_signal_target() {
#ifdef _WIN32
    auto filter = ::SetUnhandledExceptionFilter(nullptr);
    ::SetUnhandledExceptionFilter(filter);
    return reinterpret_cast<std::uintptr_t>(filter);
#else
    struct sigaction action = {};
    ::sigaction(SIGUSR1, nullptr, &action);
    return reinterpret_cast<std::uintptr_t>(action.sa_handler);
#endif
}

/// The C++20 command of `file` in `tmp`, added to `cdb` and rendered.
std::vector<std::string> cxx20_command(CompilationDatabase& cdb,
                                       Toolchain& toolchain,
                                       const TempDir& tmp,
                                       llvm::StringRef file) {
    auto path = tmp.path(file);
    cdb.add_command(tmp.root, path, std::format("clang++ -std=c++20 {}", path));
    auto ref = database_command(cdb, cdb.candidate_entries(path).front());
    ZEXPECT(toolchain.resolve(ref.command, ref.language));
    auto argv = toolchain.render(ref, cdb.files().spelling(ref.file)).argv;
    return std::vector<std::string>(argv.begin(), argv.end());
}

/// Whether the unit defines the one specialization of the function
/// template `name` its code uses.
bool defines_specialization(CompilationUnit& unit, llvm::StringRef name) {
    auto found = unit.tu()->lookup(&unit.context().Idents.get(name));
    auto* pattern = llvm::dyn_cast<clang::FunctionTemplateDecl>(found.front());
    ZASSERT(pattern);
    ZASSERT(ranges::distance(pattern->specializations()) == 1U);
    return (*pattern->specializations().begin())->isDefined();
}

/// A completion consumer that drops what clang offers.
class IgnoreCompletions final : public clang::CodeCompleteConsumer {
public:
    IgnoreCompletions() :
        clang::CodeCompleteConsumer({}),
        info(std::make_shared<clang::GlobalCodeCompletionAllocator>()) {}

    clang::CodeCompletionAllocator& getAllocator() final {
        return info.getAllocator();
    }

    clang::CodeCompletionTUInfo& getCodeCompletionTUInfo() final {
        return info;
    }

private:
    clang::CodeCompletionTUInfo info;
};

ZEST_SUITE(Compiler, Tester) {

ZEST_CASE(DirectoryAnchorsIncludes) {
    /// The entry's `directory` governs relative search paths in the
    /// compile: -Igen must resolve against it, not the process cwd.
    TempDir tmp;
    tmp.touch("gen/config.h", "#define FROM_GEN 1\n");
    tmp.touch("main.cpp", R"(
#include <config.h>
int x = FROM_GEN;
)");

    params.kind = CompilationKind::Content;
    params.input.arguments = {"clang++", "-std=c++20", "-Igen", tmp.path("main.cpp")};
    params.input.directory = tmp.root;

    auto built = clice::compile(std::move(params));
    ZASSERT(built->completed());
    ZASSERT(built->diagnostics().empty());
}

ZEST_CASE(SearchGoesPastDirectories) {
    TempDir tmp;
    tmp.touch("first/config/inner.h");
    tmp.touch("second/config", "#define FOUND 1\n");
    tmp.touch("main.cpp", R"(
#include <config>
int x = FOUND;
)");

    params.kind = CompilationKind::Content;
    params.input.arguments = {"clang++", "-std=c++20", "-Ifirst", "-Isecond", tmp.path("main.cpp")};
    params.input.directory = tmp.root;

    auto built = clice::compile(std::move(params));
    ZASSERT(built->completed());
    ZASSERT(built->diagnostics().empty());
}

ZEST_CASE(ForcedSystemHeaderPragma) {
    /// Headers the command forces in declare themselves system headers, as
    /// CMake's cmake_pch.hxx does: the headers they include stay the
    /// project's, their warnings silenced up to the end of each, along with
    /// the diagnostic pushes left open in them.
    TempDir tmp;
    tmp.touch("prefix.h", R"(
#pragma GCC system_header
#include "wrapper.h"
)");
    tmp.touch("wrapper.h", R"(
#pragma clang diagnostic push
#include "shape.h"
)");
    tmp.touch("shape.h", R"(
#pragma once
struct Shape {};
inline int ratio() { return 1 / 0; }
)");
    tmp.touch("microsoft.h", R"(
#pragma system_header
#include "panel.h"
)");
    tmp.touch("panel.h", R"(
#pragma once
struct Panel {};
inline int share() { return 2 / 0; }
)");
    tmp.touch("library.h", R"(
#pragma clang system_header
struct Library {};
)");
    // A diagnostic pragma starts from the state the last one left, which the
    // ends of the forced headers must have restored.
    tmp.touch("main.cpp", R"(
#include "library.h"
#pragma clang diagnostic ignored "-Wunused-variable"
Shape shape;
Panel panel;
Library library;
int quotient = 1 / 0;
)");

    params.kind = CompilationKind::Content;
    params.input.arguments = {"clang++",
                              "-std=c++20",
                              "-fms-extensions",
                              "-include",
                              tmp.path("prefix.h"),
                              "-include",
                              tmp.path("microsoft.h"),
                              tmp.path("main.cpp")};
    params.input.directory = tmp.root;
    auto shown = [](CompilationUnit& unit) {
        return ranges::to<std::vector>(
            unit.diagnostics() | views::filter([](const Diagnostic& diag) {
                return diag.id.value == clang::diag::warn_remainder_division_by_zero;
            }) |
            views::transform(&Diagnostic::fid));
    };

    CompilationParams showing{.kind = CompilationKind::Content, .input = params.input};
    showing.input.arguments.insert(showing.input.arguments.end() - 1, "-Wsystem-headers");
    auto built = clice::compile(std::move(params));
    ZASSERT(built->completed());
    auto system = [&](llvm::StringRef name) {
        auto found = built->tu()->lookup(&built->context().Idents.get(name));
        ZASSERT(found.isSingleResult());
        return built->context().getSourceManager().isInSystemHeader(found.front()->getLocation());
    };
    ZEXPECT(!system("Shape"));
    ZEXPECT(!system("Panel"));
    ZEXPECT(system("Library"));
    auto warned = shown(*built);
    ZASSERT(warned.size() == 1U);
    ZEXPECT(warned[0] == built->focus_file().file());

    // Under -Wsystem-headers the compiler shows a system header's warnings.
    auto unsilenced = clice::compile(std::move(showing));
    ZASSERT(unsilenced->completed());
    ZEXPECT(shown(*unsilenced).size() == 3U);
}

ZEST_CASE(OverlayNamesRedirectedFile) {
    /// A header an -ivfsoverlay maps under a virtual name is a dependency
    /// under the name of the file actually read.
    TempDir tmp;
    tmp.touch("real/config.h", "#define FROM_REAL 1\n");
    tmp.touch("main.cpp", "#include <config.h>\nint x = FROM_REAL;\n");
    auto virtual_dir = tmp.path("virtual");
    auto real_header = tmp.path("real/config.h");
    path::to_slash(virtual_dir);
    path::to_slash(real_header);
    auto overlay = std::format(R"({{
  "version": 0,
  "use-external-names": false,
  "roots": [{{
    "name": "{}",
    "type": "directory",
    "contents": [{{ "name": "config.h", "type": "file", "external-contents": "{}" }}]
  }}]
}})",
                               virtual_dir,
                               real_header);
    tmp.touch("overlay.yaml", overlay);

    params.kind = CompilationKind::Content;
    params.input.arguments = {"clang++",
                              "-std=c++20",
                              "-ivfsoverlay",
                              tmp.path("overlay.yaml"),
                              "-I" + tmp.path("virtual"),
                              tmp.path("main.cpp")};
    params.input.directory = tmp.root;

    auto built = clice::compile(std::move(params));
    ZASSERT(built->completed());
    ZASSERT(built->diagnostics().empty());
    auto real = CanonicalPath(Spelling::absolute(tmp.path("real/config.h"))).str();
    ZEXPECT(
        ranges::any_of(built->deps(), [&](const ReportedInput& dep) { return dep.path == real; }));
}

ZEST_CASE(StopCompilation) {
    std::shared_ptr<std::atomic_bool> stop = std::make_shared<std::atomic_bool>(false);

    llvm::StringRef content = R"(
int main() { return 0; }
)";
    add_focus("main.cpp", content);

    prepare();
    params.stop = stop;

    // Set stop before compilation starts — verifies the mechanism works.
    stop->store(true);

    auto built = clice::compile(std::move(params));
    ZASSERT(!built->completed());
    // Pinned distinctly from setup_fail: the worker maps this status to
    // CompileStatus::Cancelled, which the master discards without blaming
    // any PCH or PCM.
    ZASSERT(!built->setup_fail());
}

/// The fragments a header context cuts from host.cpp, `struct S {`,
/// `#include "body.h"`, `int later;`, `};` a line each, around the include.
static SynthesizedFiles host_fragments() {
    auto host = TestVFS::path("host.cpp");
    return {
        {.path = TestVFS::path(".clice-open.h"),
         .content = "struct S {\n",
         .origin = {.source = host, .runs = {{.length = 11}}},
         .entry = SynthesizedFile::Entry::Forced  },
        {.path = TestVFS::path(".clice-suffix.h"),
         .content = "int later;\n};\n",
         .origin = {.source = host, .runs = {{.source_offset = 29, .length = 14}}},
         .entry = SynthesizedFile::Entry::Appended},
    };
}

ZEST_CASE(SuffixFollowsText) {
    // Clang's buffer of the focus file goes on with the include of a header
    // context's suffix: the class the text sits in closes, and its member
    // functions read the members declared after the text. The unit's text
    // is the editor's.
    llvm::StringRef text = "int sum() { return a + later; }\nint a;";
    add_focus("body.h", text);
    prepare();
    params.input.add_focus(TestVFS::path("body.h"), text);
    params.input.add_synthesized(host_fragments());
    ZASSERT(try_compile());
    ZEXPECT(unit->diagnostics().empty());
    auto file = unit->focus_file();
    ZEXPECT(file.content() == text);
    auto buffer = unit->loaded_file_bytes(file.file());
    ZASSERT(buffer);
    ZEXPECT(buffer->starts_with(text));
    ZEXPECT(buffer->drop_front(text.size()).starts_with("\n#include "));
}

ZEST_CASE(CompletionOffsetsInText) {
    // Clang's buffer of a completion holds a NUL at the point, and goes on
    // with the include of a header context's suffix; the unit's offsets
    // past the point are the text's.
    llvm::StringRef text = "int sum() { return a + lat; }\nint a;";
    add_focus("body.h", text);
    prepare();
    params.input.add_focus(TestVFS::path("body.h"), text);
    params.input.add_synthesized(host_fragments());
    auto point = static_cast<std::uint32_t>(text.find("lat") + 3);
    params.kind = CompilationKind::Completion;
    params.completion = {
        .offset = point,
        .consumer = [](CompilationUnit&) { return std::make_unique<IgnoreCompletions>(); },
    };
    ZASSERT(try_compile());
    auto file = unit->focus_file();
    ZEXPECT(file.content() == text);
    auto buffer = unit->loaded_file_bytes(file.file());
    ZASSERT(buffer);
    ZEXPECT((*buffer)[point] == '\0');
    ZEXPECT(buffer->drop_front(text.size() + 1).starts_with("\n#include "));
    auto later = static_cast<std::uint32_t>(text.rfind("a;"));
    ZEXPECT(unit->token_spelling(file.location(later)) == "a");
    ZEXPECT(file.offset(file.location(later)) == later);
    ZEXPECT(file.offset(file.location(point)) == point);
}

ZEST_CASE(CompletionSkipsOtherBodies) {
    // A completion parses the one body it completes in: the others are
    // skipped, the error in one of them unseen.
    llvm::StringRef text = "int other() { return missing; }\nint sum() { return 1 + oth; }\n";
    add_focus("main.cpp", text);
    prepare();
    params.input.add_focus(TestVFS::path("main.cpp"), text);
    params.kind = CompilationKind::Completion;
    params.completion = {
        .offset = static_cast<std::uint32_t>(text.find("oth;") + 3),
        .consumer = [](CompilationUnit&) { return std::make_unique<IgnoreCompletions>(); },
    };
    ZASSERT(try_compile());
    ZEXPECT(ranges::none_of(unit->diagnostics(), [](const auto& diagnostic) {
        return llvm::StringRef(diagnostic.message).contains("missing");
    }));
}

ZEST_CASE(RuleSkipsIncludedBodies) {
    // A rule skipping a file's bodies skips them in every compile but the
    // file's own: the error in the header's body is unseen, the focus
    // file's shown.
    add_file("dep.h", "inline int helper() { return missing_in_header; }\n");
    add_focus("main.cpp", "#include \"dep.h\"\nint own() { return missing_in_source; }\n");
    prepare();
    params.function_bodies.rules = {{.skip = true}};
    ZASSERT(try_compile());
    auto reported = [&](llvm::StringRef name) {
        return ranges::any_of(unit->diagnostics(), [&](const auto& diagnostic) {
            return llvm::StringRef(diagnostic.message).contains(name);
        });
    };
    ZEXPECT(!reported("missing_in_header"));
    ZEXPECT(reported("missing_in_source"));
}

ZEST_CASE(OtherHeadersKeepBodies) {
    // A rule skipping one header's bodies makes clang skip bodies in the
    // whole compile, but only the files a rule names lose theirs: a
    // preamble header no rule names keeps them, and the named one included
    // past the preamble loses them.
    add_file("other.h", "inline int other() { return missing_in_other; }\n");
    add_file("dep.h", "inline int helper() { return missing_in_dep; }\n");
    add_focus("main.cpp", "#include \"other.h\"\nint own;\n#include \"dep.h\"\n");
    prepare();
    params.function_bodies.rules = {
        {.patterns = {"**/dep.h"}, .skip = true}
    };
    ZASSERT(try_compile());
    auto reported = [&](llvm::StringRef name) {
        return ranges::any_of(unit->diagnostics(), [&](const auto& diagnostic) {
            return llvm::StringRef(diagnostic.message).contains(name);
        });
    };
    ZEXPECT(reported("missing_in_other"));
    ZEXPECT(!reported("missing_in_dep"));
}

ZEST_CASE(SuffixNeedsFocus) {
    // A compile not served the focus file's text — a preamble's build, a
    // compile of the file on disk — takes no suffix.
    llvm::StringRef text = "int a;\n";
    add_focus("body.h", text);
    prepare();
    params.input.add_synthesized({host_fragments().back()});
    ZASSERT(try_compile());
    auto file = unit->focus_file();
    ZEXPECT(file.content() == text);
    ZEXPECT(unit->loaded_file_bytes(file.file()) == text);
}

ZEST_CASE(NoErrorLimit) {
    std::string content;
    for(int i = 0; i < 25; i += 1) {
        content += std::format("int f{0}() {{ return undefined_{0}; }}\n", i);
    }
    add_focus("main.cpp", content);
    prepare();
    // The driver puts its default limit on every command.
    params.input.arguments.insert(params.input.arguments.end() - 1, {"-ferror-limit", "19"});

    ZASSERT(try_compile());
    ZEXPECT(!unit->fatal_error());
    ZEXPECT(collect_errors(*unit).size() == 25);
}

ZEST_CASE(FatalError) {
    add_focus("main.cpp", R"(
import missing;
int x = 1;
)");
    ZASSERT(compile());
    ZEXPECT(unit->fatal_error());

    Tester clean;
    clean.add_focus("main.cpp", "int x = 1;\n");
    ZASSERT(clean.compile());
    ZEXPECT(!clean.unit->fatal_error());
}

ZEST_CASE(PCHBuild) {
    add_file("preamble.h", R"(
#pragma once
int preamble_func();
struct PreambleStruct { int x; };
)");

    llvm::StringRef content = R"(
#include "preamble.h"

int main() { return 0; }
)";

    add_focus("main.cpp", content);
    prepare();

    // Switch to Preamble kind for PCH building.
    params.kind = CompilationKind::Preamble;

    auto pch_path = precompiled_path("pch");
    params.output_file = pch_path;

    // Add truncated focus file buffer for preamble build.
    auto& source = sources.all_files["main.cpp"];
    auto bound = preamble_bound(source.content);
    auto main_vfs_path = TestVFS::path("main.cpp");
    params.input.add_remapped_file(main_vfs_path, source.content, bound);

    auto preamble_unit = clice::compile(std::move(params));
    ZASSERT(preamble_unit->completed());
    ZASSERT(preamble_unit->has_output());

    // started_at is sampled before the compile runs (non-zero, recent).
    ZASSERT(preamble_unit->started_at().count() > 0);

    // The deps list the files the PCH read but its focus file, each with
    // the hash of the bytes it consumed.
    std::vector<std::string> paths;
    for(auto& dep: preamble_unit->deps()) {
        paths.push_back(dep.path);
        ZEXPECT(dep.hash != 0u);
    }
    ZEXPECT(paths == std::vector{TestVFS::path("preamble.h")});
}

ZEST_CASE(CorruptPCHAttributable) {
    add_file("preamble.h", R"(
#pragma once
int preamble_func();
)");

    llvm::StringRef content = R"(
#include "preamble.h"

int main() { return preamble_func(); }
)";
    add_focus("main.cpp", content);
    prepare();

    // Consuming the PCH reads it from real disk; overlay like compile_with_pch.
    auto overlay = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(
        llvm::makeIntrusiveRefCnt<vfs::View>());
    overlay->pushOverlay(vfs);
    params.input.vfs = overlay;

    auto pch_path = precompiled_path("pch");

    auto& source = sources.all_files["main.cpp"];
    auto bound = preamble_bound(source.content);
    auto main_vfs_path = TestVFS::path("main.cpp");

    // Corruption the reader detects in-process must stay attributable to
    // the PCH — a setup failure, or a parse cut short by a fatal error
    // naming the blob — never a clean parse: that contract is what the
    // master's quality gate (retract the pair and rebuild) keys on.
    // Whole-file garbage is rejected by validation; truncation is caught
    // reading the block structure. Mid-file bit flips can instead abort the
    // process inside the bitstream reader (report_fatal_error), which in
    // production kills the worker — that shape is exercised end-to-end by
    // the integration corruption tests, not here.
    auto corrupt = [](std::string blob, std::size_t shape) -> std::string {
        return shape == 0 ? std::string(blob.size(), '\x5A')  // whole-file garbage
                          : blob.substr(0, blob.size() / 2);  // truncation
    };

    for(std::size_t shape = 0; shape < 2; shape += 1) {
        CompilationParams preamble{
            .kind = CompilationKind::Preamble,
            .input = params.input,
            .output_file = pch_path,
        };
        preamble.input.add_remapped_file(main_vfs_path, source.content, bound);
        {
            auto preamble_unit = clice::compile(std::move(preamble));
            ZASSERT(preamble_unit->has_output());
        }

        auto blob = read_file(pch_path);
        ZASSERT(blob.operator bool());
        ZASSERT(!fs::write_file(pch_path, corrupt(std::move(*blob), shape)));

        CompilationParams reuse{.kind = CompilationKind::Content, .input = params.input};
        reuse.input.pch = {pch_path, bound};
        auto content_unit = clice::compile(std::move(reuse));
        ZASSERT((content_unit->setup_fail() || content_unit->fatal_error()));
        // The signal the master's retraction keys on (pch_consume_failure):
        // a diagnostic naming the blob, or an AST-deserialization error —
        // that family's messages do not reliably carry the path ("Blob
        // ends too soon").
        bool points_at_pch = ranges::any_of(content_unit->diagnostics(), [&](auto& diag) {
            return llvm::StringRef(diag.message).contains(pch_path) ||
                   diag.id.is_deserialization_error();
        });
        ZASSERT(points_at_pch);
    }
}

ZEST_CASE(PCHIgnoresInputMtime) {
    TempDir tmp;
    tmp.touch("preamble.h", "int preamble_func();\n");
    auto header = tmp.path("preamble.h");
    auto content =
        std::format("#include \"{}\"\n\nint main() {{ return preamble_func(); }}\n", header);
    add_focus("main.cpp", content);
    prepare();

    auto overlay = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(
        llvm::makeIntrusiveRefCnt<vfs::View>());
    overlay->pushOverlay(vfs);
    params.input.vfs = overlay;

    auto pch_path = precompiled_path("pch");
    auto main_vfs_path = TestVFS::path("main.cpp");
    auto bound = preamble_bound(content);

    CompilationParams preamble{
        .kind = CompilationKind::Preamble,
        .input = params.input,
        .output_file = pch_path,
    };
    preamble.input.add_remapped_file(main_vfs_path, content, bound);
    ZASSERT(clice::compile(std::move(preamble))->has_output());

    auto compile_with = [&] {
        CompilationParams reuse{.kind = CompilationKind::Content, .input = params.input};
        reuse.input.pch = {pch_path, bound};
        return clice::compile(std::move(reuse));
    };

    // A same-bytes rewrite moves only the mtime.
    ZASSERT(set_file_mtime(header, file_mtime_ns(header) + 10'000'000'000));
    {
        auto unit = compile_with();
        ZASSERT(unit->completed());
        ZASSERT(ranges::none_of(unit->diagnostics(), [](auto& diag) {
            return diag.id.level >= DiagnosticLevel::Error;
        }));
    }

    // A size change still rejects it.
    tmp.touch("preamble.h", "int preamble_func();\nint more;\n");
    ZASSERT(!compile_with()->completed());
}

ZEST_CASE(PCHBuildAndReuse) {
    add_file("types.h", R"(
#pragma once
template <typename T>
struct Vec {
    T* data;
    int size;
};
)");

    llvm::StringRef content = R"(
#include "types.h"

int main() {
    Vec<int> v;
    v.size = 3;
    return v.size;
}
)";

    add_focus("main.cpp", content);

    ZASSERT(compile_with_pch());
    ZEXPECT(unit->diagnostics().empty());
    ZEXPECT(names(unit->top_level_decls()) == std::vector<std::string>{"main"});
}

ZEST_CASE(PCHKeepsPreambleErrors) {
    add_file("broken.h", R"(
#pragma once
int broken = undeclared_name;
int before();
)");
    add_file("after.h", R"(
#pragma once
int after();
)");

    // A missing include is fatal, and the preamble goes on past it.
    add_focus("main.cpp", R"(
#include "broken.h"
#include "missing.h"
#include "after.h"

int main() { return before() + after(); }
)");

    ZASSERT(compile_with_pch());
    ZASSERT(ranges::none_of(unit->diagnostics(),
                            [](auto& diag) { return diag.id.level >= DiagnosticLevel::Error; }));
}

ZEST_CASE(PCMBuildChain) {
    // Test that A imports B works: build PCM for B, then compile A using B's PCM.
    TempDir tmp;

    // Module B: no dependencies.
    tmp.touch("mod_b.cppm", R"(
export module mod_b;
export int b_value() { return 42; }
)");

    // Module A: imports B.
    tmp.touch("mod_a.cppm", R"(
export module mod_a;
import mod_b;
export int a_value() { return b_value() + 1; }
)");

    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    Toolchain toolchain{commands, file_table};

    // Build PCM for mod_b.
    CompilationParams params_b;
    params_b.kind = CompilationKind::ModuleInterface;
    params_b.input.arguments = cxx20_command(cdb, toolchain, tmp, "mod_b.cppm");

    auto pcm_b_path = precompiled_path("pcm");
    params_b.output_file = pcm_b_path;

    auto unit_b = clice::compile(std::move(params_b));
    ZASSERT(unit_b->completed());
    ZASSERT(unit_b->has_output());

    // Build PCM for mod_a, passing B's PCM.
    CompilationParams params_a;
    params_a.kind = CompilationKind::ModuleInterface;
    params_a.input.arguments = cxx20_command(cdb, toolchain, tmp, "mod_a.cppm");
    params_a.input.pcms.try_emplace("mod_b", pcm_b_path);

    auto pcm_a_path = precompiled_path("pcm");
    params_a.output_file = pcm_a_path;

    auto unit_a = clice::compile(std::move(params_a));
    ZASSERT(unit_a->completed());
    ZASSERT(unit_a->has_output());
}

// A file clang registers for removal on a crash makes LLVM take the crash
// signals over clice's (sys::on_crash).
ZEST_CASE(OutputsLeaveCrashesAlone) {
    TempDir tmp;
    tmp.touch("m.cppm", "export module m;\nexport int m() { return 1; }\n");
    tmp.touch("main.cpp", "int main() { return 0; }\n");

    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    Toolchain toolchain{commands, file_table};

    auto before = llvm_signal_target();
#ifndef _WIN32
    // Set up once per process, by an earlier test it would leave nothing to
    // see here.
    ZEXPECT(before == reinterpret_cast<std::uintptr_t>(SIG_DFL));
#endif

    CompilationParams module_params;
    module_params.kind = CompilationKind::ModuleInterface;
    module_params.input.arguments = cxx20_command(cdb, toolchain, tmp, "m.cppm");
    module_params.output_file = precompiled_path("pcm");
    ZASSERT(clice::compile(std::move(module_params))->has_output());

    CompilationParams pch_params;
    pch_params.kind = CompilationKind::PrecompiledHeader;
    pch_params.input.arguments = cxx20_command(cdb, toolchain, tmp, "main.cpp");
    pch_params.output_file = precompiled_path("pch");
    ZASSERT(clice::compile(std::move(pch_params))->has_output());

    ZEXPECT(llvm_signal_target() == before);
}

ZEST_CASE(PCHKeepsModuleImports) {
    TempDir tmp;
    tmp.touch("b.cppm", "export module B;\nexport int b() { return 1; }\n");
    tmp.touch("pre.h", "import B;\n");
    llvm::StringRef content = "#include \"pre.h\"\nint use() { return b(); }\n";
    tmp.touch("main.cpp", content);

    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    Toolchain toolchain{commands, file_table};

    CompilationParams module_params;
    module_params.kind = CompilationKind::ModuleInterface;
    module_params.input.arguments = cxx20_command(cdb, toolchain, tmp, "b.cppm");
    auto pcm_path = precompiled_path("pcm");
    module_params.output_file = pcm_path;
    ZASSERT(clice::compile(std::move(module_params))->has_output());

    CompilationParams preamble;
    preamble.kind = CompilationKind::Preamble;
    preamble.input.arguments = cxx20_command(cdb, toolchain, tmp, "main.cpp");
    preamble.input.pcms.try_emplace("B", pcm_path);
    auto pch_path = precompiled_path("pch");
    preamble.output_file = pch_path;
    auto bound = preamble_bound(content);

    CompilationParams params{.kind = CompilationKind::Content, .input = preamble.input};
    params.input.pch = {pch_path, bound};

    preamble.input.add_remapped_file(tmp.path("main.cpp"), content, bound);
    ZASSERT(clice::compile(std::move(preamble))->has_output());

    auto unit = clice::compile(std::move(params));
    ZASSERT(unit->completed());
    ZASSERT(ranges::none_of(unit->diagnostics(),
                            [](auto& diag) { return diag.id.level >= DiagnosticLevel::Error; }));
}

ZEST_CASE(ModulesEmbedNoSources) {
    // A module embedding its sources overrides them in a compile loading
    // it, where a precompiled header holding the same files then refuses to
    // load. The build leaves them on disk whatever it is asked: the module
    // file comes out as without the request.
    TempDir tmp;
    tmp.touch("shared.h", "#pragma once\ninline int shared() { return 1; }\n");
    tmp.touch("b.cppm", R"(module;
#include "shared.h"
export module B;
export int b() { return shared(); }
)");

    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    Toolchain toolchain{commands, file_table};
    auto pcm_path = precompiled_path("pcm");
    auto build = [&](std::optional<std::string> embedding) {
        CompilationParams params;
        params.kind = CompilationKind::ModuleInterface;
        params.input.arguments = cxx20_command(cdb, toolchain, tmp, "b.cppm");
        if(embedding) {
            // The command is cc1's: the option goes as -Xclang passes it on.
            params.input.arguments.insert(params.input.arguments.end() - 1, *embedding);
        }
        params.output_file = pcm_path;
        ZASSERT(clice::compile(std::move(params))->has_output());
        return read_file(pcm_path);
    };

    auto plain = build(std::nullopt);
    ZASSERT(plain);
    ZEXPECT(build("-fmodules-embed-all-files") == plain);
    ZEXPECT(build("-fmodules-embed-file=" + tmp.path("shared.h")) == plain);
}

ZEST_CASE(PCHWithoutModule) {
    TempDir tmp;
    tmp.touch("b.pcm", "not a module file");
    tmp.touch("pre.h", "import B;\n");
    llvm::StringRef content = "#include \"pre.h\"\nint use();\n";
    tmp.touch("main.cpp", content);

    FileTable file_table;
    CommandTable commands;
    CompilationDatabase cdb{file_table, commands};
    Toolchain toolchain{commands, file_table};
    CompilationParams preamble{
        .kind = CompilationKind::Preamble,
        .input = {.arguments = cxx20_command(cdb, toolchain, tmp, "main.cpp")},
    };
    preamble.input.pcms.try_emplace("B", tmp.path("b.pcm"));
    preamble.input.add_remapped_file(tmp.path("main.cpp"), content, preamble_bound(content));
    auto pch_path = precompiled_path("pch");
    preamble.output_file = pch_path;

    // A preamble whose module fails to load gets no PCH.
    auto unit = clice::compile(std::move(preamble));
    ZASSERT(unit->completed());
    ZEXPECT(!unit->has_output());
}

/// The preamble build of `content` as `file`.
std::unique_ptr<CompilationUnit> build_preamble(llvm::StringRef content,
                                                llvm::StringRef file = "main.cpp") {
    add_focus(file, content);
    prepare();
    params.kind = CompilationKind::Preamble;
    params.output_file = precompiled_path("pch");
    params.input.add_remapped_file(TestVFS::path(file), content, preamble_bound(content));
    return clice::compile(std::move(params));
}

ZEST_CASE(PCHInstantiatesTemplates) {
    add_file("twice.h", R"(
#pragma once
template <typename T>
T twice(T value) {
    return value + value;
}

inline int four() {
    return twice(2);
}
)");

    auto preamble = build_preamble(R"(
#include "twice.h"

int main() { return four(); }
)");
    ZASSERT(preamble->has_output());
    ZEXPECT(defines_specialization(*preamble, "twice"));
}

ZEST_CASE(PCHInstantiationFallsBack) {
    add_file("show.h", R"(
#pragma once
template <typename T>
void show(T value) {
    describe(value);
}

namespace app {
struct Point {};
}  // namespace app

inline void demo() {
    show(app::Point{});
}
)");

    // Where the preamble ends, show<app::Point> finds no describe: the PCH
    // leaves it to the parse loading it, which sees main.cpp's.
    auto preamble = build_preamble(R"(
#include "show.h"

namespace app {
void describe(Point) {}
}  // namespace app
)");
    ZASSERT(preamble->has_output());
    ZEXPECT(collect_errors(*preamble).empty());
    ZEXPECT(!defines_specialization(*preamble, "show"));
}

ZEST_CASE(PCHInstantiatesPastErrors) {
    add_file("twice.h", R"(
#pragma once
template <typename T>
T twice(T value) {
    return value + value;
}

inline int four() {
    return twice(2);
}
)");

    // The missing header is an error of the preamble itself, raised before
    // it ends: the PCH still instantiates what the preamble uses.
    auto preamble = build_preamble(R"(
#include "twice.h"
#include "missing.h"

int main() { return four(); }
)");
    ZASSERT(preamble->has_output());
    ZEXPECT(collect_errors(*preamble).size() == 1U);
    ZEXPECT(defines_specialization(*preamble, "twice"));
}

ZEST_CASE(PCHOfCyclicHeader) {
    add_file("b.h", R"(
#ifndef B_H
#define B_H
#include "a.h"
struct B {};
#endif
)");

    // The header's preamble reaches it again through b.h.
    auto preamble = build_preamble(R"(
#ifndef A_H
#define A_H
#include "b.h"
struct A : B {};
#endif
)",
                                   "a.h");
    ZASSERT(preamble->has_output());
    ZEXPECT(collect_errors(*preamble).empty());

    ZASSERT(compile_with_pch());
    ZEXPECT(collect_errors(*unit).empty());
}

ZEST_CASE(CycleGuardAfterInclude) {
    add_file("common.h", R"(
#pragma once
struct Common {};
)");
    add_file("b.h", R"(
#include "common.h"
#ifndef B_H
#define B_H
#include "a.h"
struct B : Common {};
#endif
)");

    // The guard follows an include, as SDL's headers write it.
    auto preamble = build_preamble(R"(
#include "common.h"
#ifndef A_H
#define A_H
#include "b.h"
struct A : B {};
#endif
)",
                                   "a.h");
    ZASSERT(preamble->has_output());
    ZEXPECT(collect_errors(*preamble).empty());

    ZASSERT(compile_with_pch());
    ZEXPECT(collect_errors(*unit).empty());
}

ZEST_CASE(DepsExcludeFocus) {
    auto suffix = TestVFS::path(".clice-suffix.h");
    auto host = TestVFS::path("host.cpp");
    add_file("b.h",
             std::format(R"(
#ifndef B_H
#define B_H
#include "a.h"
#if __has_include("a.h") && __has_include("{}")
struct B {{}};
#endif
#endif
)",
                         suffix));

    llvm::StringRef header = R"(
#ifndef A_H
#define A_H
struct Forward;
#include "b.h"
struct A : B {};
#endif
)";
    add_focus("a.h", header);
    prepare();
    params.input.add_focus(TestVFS::path("a.h"), header);
    params.input.add_synthesized({
        {.path = suffix,
         .content = "#if __INCLUDE_LEVEL__ == 1\n#endif\n",
         .origin = {.source = host},
         .entry = SynthesizedFile::Entry::Appended},
    });
    ZASSERT(try_compile());
    ZEXPECT(collect_errors(*unit).empty());

    auto deps = unit->deps();
    ZEXPECT(ranges::contains(deps, TestVFS::path("b.h"), &ReportedInput::path));
    ZEXPECT(!ranges::contains(deps, TestVFS::path("a.h"), &ReportedInput::path));
    ZEXPECT(!ranges::contains(deps, host, &ReportedInput::path));
    ZEXPECT(!ranges::contains(deps, suffix, &ReportedInput::path));
}

ZEST_CASE(SetupFailDepsEmpty) {
    CompilationParams missing{
        .kind = CompilationKind::Content,
        .input = {.arguments = {"clang++", "-fsyntax-only", "/nonexistent/missing.cpp"}},
    };
    auto failed = clice::compile(std::move(missing));
    ZASSERT(failed->setup_fail());
    ZEXPECT(failed->deps().empty());

    CompilationParams invalid{
        .kind = CompilationKind::Content,
        .input = {.arguments = {}},
    };
    auto empty = clice::compile(std::move(invalid));
    ZASSERT(empty->setup_fail());
    ZEXPECT(empty->deps().empty());
}

ZEST_CASE(PreambleDepsExcludeFocus) {
    add_file("b.h", R"(
#ifndef B_H
#define B_H
#if __has_include("a.h")
struct B {};
#endif
#endif
)");

    auto preamble = build_preamble(R"(
#ifndef A_H
#define A_H
#include "b.h"
struct A : B {};
#endif
)",
                                   "a.h");
    ZASSERT(preamble->has_output());
    auto deps = preamble->deps();
    ZEXPECT(ranges::contains(deps, TestVFS::path("b.h"), &ReportedInput::path));
    ZEXPECT(!ranges::contains(deps, TestVFS::path("a.h"), &ReportedInput::path));
}

ZEST_CASE(RefusedPCHFallsBack) {
    add_file("shapes.h", R"(
#pragma once
inline int scale() { return SCALE; }
)");
    add_focus("main.cpp", R"(
#include "shapes.h"

int main() { return scale(); }
)");
    prepare();

    auto overlay = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(
        llvm::makeIntrusiveRefCnt<vfs::View>());
    overlay->pushOverlay(vfs);
    params.input.vfs = overlay;

    auto pch_path = precompiled_path("pch");
    CompilationParams header{
        .kind = CompilationKind::PrecompiledHeader,
        .input = params.input,
        .output_file = pch_path,
    };
    auto& arguments = header.input.arguments;
    arguments.pop_back();
    arguments.back() = "c++-header";
    arguments.push_back("-DSCALE=1");
    arguments.push_back(TestVFS::path("shapes.h"));
    ZASSERT(clice::compile(std::move(header))->has_output());

    auto compile_with = [&](llvm::StringRef define) {
        CompilationParams consumer{.kind = CompilationKind::Content, .input = params.input};
        consumer.input.arguments.insert(consumer.input.arguments.end() - 1, define.str());
        consumer.input.pch = {pch_path, 0};
        return clice::compile(std::move(consumer));
    };
    auto scale_from_pch = [](CompilationUnit& unit) {
        auto found = unit.tu()->lookup(&unit.context().Idents.get("scale"));
        return !found.empty() && found.front()->isFromASTFile();
    };

    auto matching = compile_with("-DSCALE=1");
    ZASSERT(matching->completed());
    ZEXPECT(scale_from_pch(*matching));

    auto conflicting = compile_with("-DSCALE=2");
    ZASSERT(conflicting->completed());
    ZEXPECT(collect_errors(*conflicting).empty());
    ZEXPECT(!scale_from_pch(*conflicting));

    // Bytes clang cannot read are the PCH's fault: the failure stays.
    auto blob = read_file(pch_path);
    ZASSERT(blob.operator bool());
    ZASSERT(!fs::write_file(pch_path, std::string(blob->size(), '\x5A')));
    auto corrupt = compile_with("-DSCALE=1");
    ZEXPECT((corrupt->setup_fail() || corrupt->fatal_error()));
}

};  // ZEST_SUITE(Compiler)

ZEST_SUITE(PreambleHash) {

ZEST_CASE(StableForBodyChanges) {
    // Same preamble (#include lines) but different body → same hash → PCH reusable.
    llvm::StringRef v1 = R"cpp(
#include "a.h"
#include "b.h"
int x = 1;
)cpp";
    llvm::StringRef v2 = R"cpp(
#include "a.h"
#include "b.h"
int x = 2;
void foo() {}
)cpp";

    auto bound1 = preamble_bound(v1);
    auto bound2 = preamble_bound(v2);
    ZEXPECT(bound1 == bound2);

    auto hash1 = llvm::xxh3_64bits(v1.substr(0, bound1));
    auto hash2 = llvm::xxh3_64bits(v2.substr(0, bound2));
    ZEXPECT(hash1 == hash2);
}

ZEST_CASE(ChangesForNewInclude) {
    // Different preamble (#include added) → different hash → PCH must rebuild.
    llvm::StringRef v1 = R"cpp(
#include "a.h"
int x = 1;
)cpp";
    llvm::StringRef v2 = R"cpp(
#include "a.h"
#include "b.h"
#include "vfs/file_system.h"
int x = 1;
)cpp";

    auto bound1 = preamble_bound(v1);
    auto bound2 = preamble_bound(v2);
    ZEXPECT(bound1 != bound2);

    auto hash1 = llvm::xxh3_64bits(v1.substr(0, bound1));
    auto hash2 = llvm::xxh3_64bits(v2.substr(0, bound2));
    ZEXPECT(hash1 != hash2);
}

ZEST_CASE(ZeroBoundNoPCH) {
    // No preprocessor directives → bound is 0 → PCH should be skipped.
    llvm::StringRef code = R"cpp(
int main() { return 0; }
)cpp";

    auto bound = preamble_bound(code);
    ZEXPECT(bound == 0u);
}

};  // ZEST_SUITE(PreambleHash)

}  // namespace

}  // namespace clice::testing
