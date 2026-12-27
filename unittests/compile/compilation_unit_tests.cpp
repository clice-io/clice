module;

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winioctl.h>
#endif

module clice;

import :compile.compilation;
import :compile.directive;
import :syntax.header_context;
import :syntax.preamble;
import :unittests.utils;
import :unittests.utils.temp_dir;
import :unittests.utils.tester;
import :vfs.file_system;
import :vfs.file_table;
import :vfs.path;

namespace clice::testing {

namespace {

/// What the context tests cut from host.cpp, which includes body.h between
/// the open and the close of a class: its text before the class, the
/// class's opening, its include of body.h, and the class's last member
/// and closing.
constexpr llvm::StringRef host_prefix = "#include \"dep.h\"\n";
constexpr llvm::StringRef host_open = "struct S {\n";
constexpr llvm::StringRef host_include = "#include \"body.h\"\n";
constexpr llvm::StringRef host_suffix = "int later;\n};\n";

/// The #line marker a context puts ahead of the text it copies.
constexpr llvm::StringRef marker = "#line 1 \"host.cpp\"\n";

/// What a unit's derivation reads: it counts its builds, and reads the AST
/// when it is released.
struct Reader {
    explicit Reader(CompilationUnit& unit) : first(unit.top_level_decls().front()) {
        built += 1;
    }

    ~Reader() {
        released = llvm::cast<clang::NamedDecl>(first)->getName().str();
    }

    const clang::Decl* first;

    inline static int built = 0;

    inline static std::string released;
};

#ifdef _WIN32
/// Make `link` a WSL symlink to `target`, the kind WSL and Cygwin's `ln -s`
/// make: a reparse point Win32 does not follow.
void make_wsl_symlink(llvm::StringRef link, llvm::StringRef target) {
    std::wstring name;
    ZASSERT(llvm::ConvertUTF8toWide(link, name));
    HANDLE file = ::CreateFileW(name.c_str(),
                                GENERIC_WRITE,
                                0,
                                nullptr,
                                CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL,
                                nullptr);
    ZASSERT(file != INVALID_HANDLE_VALUE);
    struct {
        DWORD tag = 0xA000001D;
        WORD length;
        WORD reserved = 0;
        DWORD version = 2;
    } header{.length = static_cast<WORD>(sizeof(DWORD) + target.size())};
    std::string data(reinterpret_cast<const char*>(&header), sizeof(header));
    data += target;
    DWORD returned = 0;
    bool set = ::DeviceIoControl(file,
                                 FSCTL_SET_REPARSE_POINT,
                                 data.data(),
                                 static_cast<DWORD>(data.size()),
                                 nullptr,
                                 0,
                                 &returned,
                                 nullptr);
    ::CloseHandle(file);
    ZASSERT(set);
}

/// `path` as WSL spells it: `C:\x` is `/mnt/c/x`.
std::string wsl_path(llvm::StringRef path) {
    std::string result = "/mnt/";
    result += llvm::toLower(path[0]);
    result += path.drop_front(2);
    path::to_slash(result);
    return result;
}
#endif

ZEST_SUITE(CompilationUnit, Tester) {

/// The id of the file `name` of the test.
clang::FileID file(llvm::StringRef name) {
    return unit->file_id(TestVFS::path(name));
}

/// Compile `text` as body.h in host.cpp's context, the way a header context
/// serves it: the prefix the command -includes, behind a marker; the
/// opening of the class, entered next; the suffix after the text.
bool compile_in_context(llvm::StringRef text) {
    add_file("dep.h", "int dep;\n");
    add_focus("body.h", text);
    prepare();
    params.input.add_focus(TestVFS::path("body.h"), text);
    auto host = TestVFS::path("host.cpp");
    auto prefix = TestVFS::path(".clice-prefix.h");
    auto run = [](std::size_t offset, std::size_t source_offset, std::size_t length) {
        return SourceRun{.offset = static_cast<std::uint32_t>(offset),
                         .source_offset = static_cast<std::uint32_t>(source_offset),
                         .length = static_cast<std::uint32_t>(length)};
    };
    params.input.add_synthesized({
        {.path = prefix,
         .content = std::format("{}{}", marker, host_prefix),
         .origin = {.source = host, .runs = {run(marker.size(), 0, host_prefix.size())}},
         .entry = SynthesizedFile::Entry::Prefix},
        {.path = TestVFS::path(".clice-open.h"),
         .content = host_open.str(),
         .origin = {.source = host, .runs = {run(0, host_prefix.size(), host_open.size())}},
         .entry = SynthesizedFile::Entry::Forced},
        {.path = TestVFS::path(".clice-suffix.h"),
         .content = host_suffix.str(),
         .origin = {.source = host,
                    .runs = {run(0,
                                 host_prefix.size() + host_open.size() + host_include.size(),
                                 host_suffix.size())}},
         .entry = SynthesizedFile::Entry::Appended},
    });
    params.input.arguments.insert(params.input.arguments.end() - 1, {"-include", prefix});
    if(!try_compile()) {
        return false;
    }
    ZEXPECT(unit->diagnostics().empty());
    return true;
}

ZEST_CASE(FileIds) {
    add_files("main.cpp", R"cpp(
#[once.h]
#pragma once
int once;
#[twice.h]
extern int twice;
#[unused.h]
#[main.cpp]
#include "once.h"
#include "once.h"
#include "twice.h"
#include "twice.h"
#define ZERO 0
int zero = ZERO;
)cpp");
    ZASSERT(compile());
    auto focus = unit->focus_file().file();
    auto& includes = unit->directives()[focus].includes;
    ZASSERT(includes.size() == 4U);
    auto& SM = unit->context().getSourceManager();

    ZEXPECT(file("once.h") == includes[0].fid);
    ZEXPECT(unit->file_id(declared("once")->getLocation()) == includes[0].fid);

    // A file entered twice has an id each time; the file's is the first.
    ZEXPECT(includes[2].fid != includes[3].fid);
    ZEXPECT(file("twice.h") == includes[2].fid);
    ZEXPECT(unit->file_id(*SM.getFileEntryRefForID(includes[3].fid)) == includes[2].fid);

    ZEXPECT(file("unused.h").isInvalid());
    ZEXPECT(file("missing.h").isInvalid());

    ZEXPECT(unit->file_id(declared("zero")->getLocation()) == focus);
    auto expansion = unit->file_id(declared("zero")->getInit()->getBeginLoc());
    ZEXPECT(expansion != focus);
    ZEXPECT(SM.getSLocEntry(expansion).isExpansion());
}

ZEST_CASE(FilePaths) {
    add_file("proj/inc/deep.h", "int deep;\n");
    add_focus("proj/main.cpp", "#include <deep.h>\n#if __has_include(<deep.h>)\n#endif\n");
    prepare();
    params.input.directory = TestVFS::path("proj");
    params.input.arguments.insert(params.input.arguments.end() - 1, "-Iinc");
    ZASSERT(try_compile());
    auto& directive = unit->directives()[unit->focus_file().file()];
    ZASSERT(directive.includes.size() == 1U);
    ZASSERT(directive.has_includes.size() == 1U);
    ZASSERT(directive.has_includes[0].file);

    // `-Iinc` finds the header relative to the compile's directory.
    auto path = unit->file_path(directive.includes[0].fid);
    ZEXPECT(path == TestVFS::path("proj/inc/deep.h"));
    ZEXPECT(path.data()[path.size()] == '\0');
    ZEXPECT(unit->file_path(*directive.has_includes[0].file) == TestVFS::path("proj/inc/deep.h"));
    ZEXPECT(unit->file_path(unit->focus_file().file()) == TestVFS::path("proj/main.cpp"));
}

ZEST_CASE(FilePathResolvesLinks) {
    TempDir tmp;
    tmp.touch("real/a.h", "extern int a;\n");
    ZASSERT(!fs::create_symlink(tmp.path("real/a.h"), tmp.path("link.h")));
    tmp.touch("main.cpp", "#include \"link.h\"\n#if __has_include(\"link.h\")\n#endif\n");
    prepare();
    params.input.vfs = llvm::makeIntrusiveRefCnt<vfs::View>();
    params.input.arguments.back() = tmp.path("main.cpp");
    ZASSERT(try_compile());
    auto& directive = unit->directives()[unit->focus_file().file()];
    ZASSERT(directive.includes.size() == 1U);
    ZASSERT(directive.has_includes.size() == 1U);
    ZASSERT(directive.has_includes[0].file);
    auto real = CanonicalPath(Spelling::absolute(tmp.path("real/a.h")));
    ZEXPECT(unit->file_path(directive.includes[0].fid) == real.str());
    ZEXPECT(unit->file_path(*directive.has_includes[0].file) == real.str());
}

#ifdef _WIN32
ZEST_CASE(FilePathResolvesWslLinks) {
    TempDir tmp;
    tmp.touch("real/a.h", "extern int a;\n");
    tmp.touch("real/b.h", "extern int b;\n");
    tmp.touch("real/c.h", "extern int c;\n");
    make_wsl_symlink(tmp.path("a.h"), "real/a.h");
    make_wsl_symlink(tmp.path("dir"), "real");
    make_wsl_symlink(tmp.path("c.h"), wsl_path(tmp.path("real/c.h")));
    tmp.touch("main.cpp", "#include \"a.h\"\n#include \"dir/b.h\"\n#include \"c.h\"\n");
    prepare();
    params.input.vfs = llvm::makeIntrusiveRefCnt<vfs::View>();
    params.input.arguments.back() = tmp.path("main.cpp");
    ZASSERT(try_compile());
    ZEXPECT(unit->diagnostics().empty());
    auto& includes = unit->directives()[unit->focus_file().file()].includes;
    ZASSERT(includes.size() == 3U);
    for(auto [include, real]:
        views::zip(includes, std::array{"real/a.h", "real/b.h", "real/c.h"})) {
        ZEXPECT(unit->file_path(include.fid) ==
                CanonicalPath(Spelling::absolute(tmp.path(real))).str());
    }
}

ZEST_CASE(WslLinkToPosixPathReported) {
    TempDir tmp;
    make_wsl_symlink(tmp.path("a.h"), "/usr/include/a.h");
    tmp.touch("main.cpp", "#include \"a.h\"\n");
    prepare();
    params.input.vfs = llvm::makeIntrusiveRefCnt<vfs::View>();
    params.input.arguments.back() = tmp.path("main.cpp");
    ZASSERT(try_compile());
    ZASSERT(unit->diagnostics().size() == 1U);
    ZEXPECT(
        llvm::StringRef(unit->diagnostics()[0].message).contains("WSL symlink to a POSIX path"));
}
#endif

ZEST_CASE(HardLinksSharePath) {
    TempDir tmp;
    tmp.touch("a.h", "extern int a;\n");
    ZASSERT(!fs::create_hard_link(tmp.path("a.h"), tmp.path("b.h")));
    tmp.touch("main.cpp", "#include \"a.h\"\n#include \"b.h\"\n");
    prepare();
    params.input.vfs = llvm::makeIntrusiveRefCnt<vfs::View>();
    params.input.arguments.back() = tmp.path("main.cpp");
    ZASSERT(try_compile());
    auto& includes = unit->directives()[unit->focus_file().file()].includes;
    ZASSERT(includes.size() == 2U);
    auto first = CanonicalPath(Spelling::absolute(tmp.path("a.h")));
    ZEXPECT(unit->file_path(includes[0].fid) == first.str());
    ZEXPECT(unit->file_path(includes[1].fid) == first.str());
}

ZEST_CASE(ProjectRoot) {
    add_focus("main.cpp", "int x;\n");
    prepare();
    params.input.project_root = TestVFS::path("project");
    ZASSERT(try_compile());
    ZEXPECT(unit->project_root() == TestVFS::path("project"));
}

ZEST_CASE(OtherFileText) {
    add_files("main.cpp", R"cpp(
#[a.h]
§(line)⟦// one⟧
int a; §(block)⟦/* two */⟧
int §(b)b;
#[main.cpp]
#include "a.h"
)cpp");
    ZASSERT(compile());
    auto header = file("a.h");
    ZEXPECT(unit->file_content(header) == sources.all_files["a.h"].content);

    auto position = unit->positions(header).position(point("b", "a.h"), PositionEncoding::UTF8);
    ZASSERT(position);
    ZEXPECT(position->line == 2U);
    ZEXPECT(position->character == 4U);

    auto comments = unit->comments(header);
    ZASSERT(comments.size() == 2U);
    ZEXPECT(comments[0].kind == LexicalInfo::Comment::Kind::Line);
    ZEXPECT(comments[0].range == range("line", "a.h"));
    ZEXPECT(comments[1].kind == LexicalInfo::Comment::Kind::Block);
    ZEXPECT(comments[1].range == range("block", "a.h"));

    auto& lexical = unit->lexical(header);
    ZEXPECT(lexical.comments.size() == 2U);
    auto code = lexical.code_from(0);
    ZASSERT(!code.empty());
    ZEXPECT(code.front().text(unit->file_content(header)) == "int");
}

ZEST_CASE(FocusTextAsEdited) {
    llvm::StringRef text = "// note\nint sum() { return a + later; }\nint a;";
    ZASSERT(compile_in_context(text));
    auto focus = unit->focus_file();
    ZEXPECT(unit->file_content(focus.file()) == text);
    ZEXPECT(focus.content() == text);
    ZEXPECT(unit->loaded_file_bytes(focus.file())->size() > text.size());
    ZEXPECT(unit->positions(focus.file()).size() == text.size());
    ZEXPECT(focus.positions().size() == text.size());

    // Clang reads the include of the suffix past the text, which is no line
    // of it.
    ZEXPECT(focus.lexical().directives.empty());
    ZEXPECT(&unit->lexical(focus.file()) == &focus.lexical());
    auto comments = unit->comments(focus.file());
    ZASSERT(comments.size() == 1U);
    ZEXPECT(comments[0].range == LocalSourceRange{0, 7});
}

ZEST_CASE(FromContext) {
    ZASSERT(compile_in_context("int a;\n"));
    ZEXPECT(unit->from_context(file(".clice-prefix.h")));
    ZEXPECT(unit->from_context(file(".clice-open.h")));
    ZEXPECT(unit->from_context(file(".clice-suffix.h")));
    ZEXPECT(unit->from_context(file("dep.h")));
    ZEXPECT(!unit->from_context(unit->focus_file().file()));

    Tester plain;
    plain.add_file("a.h", "int a;\n");
    plain.add_focus("main.cpp", "#include \"a.h\"\n");
    ZASSERT(plain.compile());
    ZEXPECT(!plain.unit->from_context(plain.unit->file_id(TestVFS::path("a.h"))));
}

ZEST_CASE(FragmentPath) {
    ZASSERT(compile_in_context("int a;\n"));
    auto open = file(".clice-open.h");
    auto& SM = unit->context().getSourceManager();
    ZEXPECT(unit->file_path(open) == TestVFS::path("host.cpp"));
    ZEXPECT(unit->file_path(*SM.getFileEntryRefForID(open)) == TestVFS::path("host.cpp"));
    ZEXPECT(unit->file_path(file("dep.h")) == TestVFS::path("dep.h"));
    ZEXPECT(unit->file_path(unit->focus_file().file()) == TestVFS::path("body.h"));
}

ZEST_CASE(SourceOf) {
    ZASSERT(compile_in_context("int a;\n"));
    auto prefix = file(".clice-prefix.h");
    auto host = TestVFS::path("host.cpp");

    ZEXPECT(!unit->source_of({prefix, 2}));
    auto copied = unit->source_of({prefix, static_cast<std::uint32_t>(marker.size())});
    ZASSERT(copied);
    ZEXPECT(copied->path == host);
    ZEXPECT(copied->offset == 0U);
    auto end =
        unit->source_of({prefix, static_cast<std::uint32_t>(marker.size() + host_prefix.size())});
    ZASSERT(end);
    ZEXPECT(end->offset == host_prefix.size());

    auto name = unit->source_of(unit->seen_at(declared<clang::CXXRecordDecl>("S")->getLocation()));
    ZASSERT(name);
    ZEXPECT(name->path == host);
    ZEXPECT(name->offset == host_prefix.size() + host_open.find('S'));

    auto own = unit->source_of({unit->focus_file().file(), 4});
    ZASSERT(own);
    ZEXPECT(own->path == TestVFS::path("body.h"));
    ZEXPECT(own->offset == 4U);
}

ZEST_CASE(EnclosesFocusFile) {
    ZASSERT(compile_in_context("int a;\n"));
    const auto* record = declared<clang::CXXRecordDecl>("S");
    ZEXPECT(unit->encloses_focus_file(record));
    ZEXPECT(!unit->encloses_focus_file(declared("dep")));
    for(const auto* field: record->fields()) {
        ZEXPECT(!unit->encloses_focus_file(field));
    }
}

ZEST_CASE(PreambleFiles) {
    add_files("main.cpp", R"cpp(
#[a.h]
#include "c.h"
#[c.h]
int c;
#[b.h]
int b;
#[forced.h]
int forced;
#[main.cpp]
#include "a.h"
int x;
#include "b.h"
)cpp");
    prepare();
    params.input.arguments.insert(params.input.arguments.end() - 1,
                                  {"-include", TestVFS::path("forced.h")});
    ZASSERT(try_compile());
    ZEXPECT(unit->in_preamble(file("forced.h")));
    ZEXPECT(unit->in_preamble(file("a.h")));
    ZEXPECT(unit->in_preamble(file("c.h")));
    ZEXPECT(!unit->in_preamble(file("b.h")));
    ZEXPECT(!unit->in_preamble(unit->focus_file().file()));
}

ZEST_CASE(LoadedFileContent) {
    add_files("main.cpp", R"cpp(
#[a.h]
int a;
#[b.h]
int b;
#[main.cpp]
#include "a.h"
int x;
#include "b.h"
)cpp");
    ZASSERT(compile_with_pch());
    // The PCH served a.h: this compile never read it.
    ZEXPECT(!unit->loaded_file_bytes(file("a.h")));
    ZEXPECT(unit->loaded_file_bytes(file("b.h")) == "int b;\n");
}

ZEST_CASE(OffsetsSkipBom) {
    // Clang reads a header as the compiler does, its byte order mark kept;
    // the unit reports and takes offsets in the text the mark leaves out.
    llvm::StringRef bytes = "\xEF\xBB\xBFint a;\n";
    add_file("a.h", bytes);
    add_focus("main.cpp", "#include \"a.h\"\n");
    ZASSERT(compile());
    auto header = file("a.h");
    ZEXPECT(unit->file_content(header) == "int a;\n");
    ZEXPECT(unit->loaded_file_bytes(header) == bytes);
    auto location = declared("a")->getLocation();
    ZEXPECT(unit->written_at(location) == FileOffset{header, 4});
    ZEXPECT(unit->create_location(header, 4) == location);
    // A place in the mark itself is the start of the text.
    ZEXPECT(unit->written_at(location.getLocWithOffset(-7)) == FileOffset{header, 0});
    // A location of no file, an implicit declaration's, is in no text.
    ZEXPECT(unit->written_at(clang::SourceLocation()) == FileOffset{});
    // The compile read the bytes.
    auto deps = unit->deps();
    auto dep = ranges::find(deps, TestVFS::path("a.h"), &ReportedInput::path);
    ZASSERT(dep != deps.end());
    ZEXPECT(dep->hash == vfs::content_hash(bytes));
}

ZEST_CASE(PrecompiledHeaderWhole) {
    add_files("whole.h", R"cpp(
#[early.h]
int early;
#[late.h]
int late;
#[whole.h]
#include "early.h"
int between;
#include "late.h"
)cpp");
    prepare();
    params.kind = CompilationKind::PrecompiledHeader;
    params.output_file = precompiled_path("pch");
    *(params.input.arguments.end() - 2) = "c++-header";
    ZASSERT(try_compile());
    ZEXPECT(unit->in_preamble(file("late.h")));
}

ZEST_CASE(ContextPreamble) {
    // The prefix is the context's part ahead of the braces the header sits
    // in, the open fragment and the suffix the part inside.
    ZASSERT(compile_in_context("int a;\n"));
    ZEXPECT(unit->in_preamble(file(".clice-prefix.h")));
    ZEXPECT(unit->in_preamble(file("dep.h")));
    ZEXPECT(!unit->in_preamble(file(".clice-open.h")));
    ZEXPECT(!unit->in_preamble(file(".clice-suffix.h")));
}

ZEST_CASE(SystemHeaders) {
    add_file("sys/lib.h", "int library;\n");
    add_focus("main.cpp", "#include <lib.h>\nint own;\n");
    prepare();
    params.input.arguments.insert(params.input.arguments.end() - 1,
                                  {"-isystem", TestVFS::path("sys")});
    ZASSERT(try_compile());
    auto library = declared("library")->getLocation();
    ZEXPECT(unit->in_system_header(library));
    ZEXPECT(unit->in_library(library));
    auto own = declared("own")->getLocation();
    ZEXPECT(!unit->in_system_header(own));
    ZEXPECT(!unit->in_library(own));
}

ZEST_CASE(SystemHeaderAsFocus) {
    // The nearest search directory above a header compiled as the focus file
    // tells whether the files including it see a system header.
    auto compile_header = [](Tester& header, llvm::StringRef focus, llvm::StringRef other) {
        header.add_file(other, "int other;\n");
        header.add_focus(focus, "int own;\n");
        header.prepare();
        auto& arguments = header.params.input.arguments;
        *(arguments.end() - 2) = "c++-header";
        arguments.insert(arguments.end() - 1,
                         {"-isystem", TestVFS::path("sys"), "-I", TestVFS::path("sys/app")});
        return header.try_compile();
    };

    Tester library;
    ZASSERT(compile_header(library, "sys/lib.h", "sys/app/app.h"));
    auto own = library.declared("own")->getLocation();
    ZEXPECT(library.unit->in_system_header(own));
    ZEXPECT(!library.unit->in_library(own));

    Tester app;
    ZASSERT(compile_header(app, "sys/app/app.h", "sys/lib.h"));
    ZEXPECT(!app.unit->in_system_header(app.declared("own")->getLocation()));
}

ZEST_CASE(LibraryPastLineMarker) {
    add_focus("main.ii", R"cpp(int own;
# 1 "/usr/include/lib.h" 1 3
int library;
)cpp");
    ZASSERT(compile());
    ZEXPECT(!unit->in_library(declared("own")->getLocation()));
    ZEXPECT(unit->in_library(declared("library")->getLocation()));
}

ZEST_CASE(BodyRulesFirstDecides) {
    // Of the rules matching a file, the first to say decides each of skip
    // and index; a file no rule names keeps the compile's choice, its bodies
    // indexed unless it is a system header's.
    add_file("sys/lib.h", "int library;\n");
    add_file("third/dep.h", "int dep;\n");
    add_file("own.h", "int own_header;\n");
    add_focus("main.cpp", R"cpp(#include <lib.h>
#include "third/dep.h"
#include "own.h"
int own;
)cpp");
    prepare();
    params.input.arguments.insert(params.input.arguments.end() - 1,
                                  {"-isystem", TestVFS::path("sys")});
    params.function_bodies.rules = {
        {.patterns = {"**/third/**"}, .skip = true},
        {.patterns = {"**/third/**", "**/lib.h"}, .skip = false, .index = true},
    };
    ZASSERT(try_compile());

    ZEXPECT(unit->skips_bodies(file("third/dep.h")) == true);
    // A file whose bodies are skipped has none to index.
    ZEXPECT(!unit->indexes_bodies(declared("dep")->getLocation()));

    ZEXPECT(unit->skips_bodies(file("sys/lib.h")) == false);
    ZEXPECT(unit->indexes_bodies(declared("library")->getLocation()));

    ZEXPECT(!unit->skips_bodies(file("own.h")).has_value());
    ZEXPECT(unit->indexes_bodies(declared("own_header")->getLocation()));
}

ZEST_CASE(BodyRuleMatchesReachedPath) {
    // A rule's pattern matches the path the compile reached a file by too:
    // a linked directory (Bazel's external/) whose files lie elsewhere.
    TempDir tmp;
    tmp.touch("cache/lib/lib.h", "int library;\n");
    tmp.mkdir("external");
    ZASSERT(!fs::create_directory_symlink(tmp.path("cache/lib"), tmp.path("external/lib")));
    tmp.touch("main.cpp", "#include \"external/lib/lib.h\"\nint own;\n");
    prepare();
    params.input.vfs = llvm::makeIntrusiveRefCnt<vfs::View>();
    params.input.arguments.back() = tmp.path("main.cpp");
    params.function_bodies.rules = {
        {.patterns = {"**/external/**"}, .skip = true}
    };
    ZASSERT(try_compile());
    auto& includes = unit->directives()[unit->focus_file().file()].includes;
    ZASSERT(includes.size() == 1U);
    ZEXPECT(unit->skips_bodies(includes[0].fid) == true);
}

ZEST_CASE(LibraryBodiesUnindexed) {
    add_file("sys/lib.h", "int library;\n");
    add_focus("main.cpp", "#include <lib.h>\nint own;\n");
    prepare();
    params.input.arguments.insert(params.input.arguments.end() - 1,
                                  {"-isystem", TestVFS::path("sys")});
    ZASSERT(try_compile());
    ZEXPECT(!unit->indexes_bodies(declared("library")->getLocation()));
    ZEXPECT(unit->indexes_bodies(declared("own")->getLocation()));
}

ZEST_CASE(OpenFileBodiesIndexed) {
    // A rule leaving a file's bodies out holds in the file's own unit, but
    // not in the editor's compile of it.
    add_focus("main.cpp", "int own;\n");
    for(auto compilation: {CompilationKind::Whole, CompilationKind::Content}) {
        kind = compilation;
        prepare();
        params.function_bodies.rules = {
            {.patterns = {"**/main.cpp"}, .index = false},
        };
        ZASSERT(try_compile());
        ZEXPECT(unit->indexes_bodies(declared("own")->getLocation()) ==
                (compilation == CompilationKind::Content));
    }
}

ZEST_CASE(BuiltinFiles) {
    add_files("main.cpp", R"cpp(
#[a.h]
int header;
#[main.cpp]
#include "a.h"
#define CAT(a, b) a##b
int CAT(pas, ted) = FROM_COMMAND;
)cpp");
    prepare();
    params.input.arguments.insert(params.input.arguments.end() - 1, "-DFROM_COMMAND=1");
    ZASSERT(try_compile());
    auto definitions = unit->macro_definitions("FROM_COMMAND");
    ZASSERT(definitions.size() == 1U);
    ZEXPECT(unit->is_builtin_file(unit->file_id(definitions[0]->getDefinitionLoc())));
    ZEXPECT(unit->is_builtin_file(unit->written_at(declared("pasted")->getLocation()).file));
    ZEXPECT(!unit->is_builtin_file(unit->focus_file().file()));
    ZEXPECT(!unit->is_builtin_file(file("a.h")));
}

ZEST_CASE(IncludeLocation) {
    add_files("main.cpp", R"cpp(
#[a.h]
int header;
#[main.cpp]
§(include)⟦#include "a.h"⟧
int own = FROM_COMMAND;
)cpp");
    prepare();
    params.input.arguments.insert(params.input.arguments.end() - 1, "-DFROM_COMMAND=1");
    ZASSERT(try_compile());
    auto focus = unit->focus_file().file();
    auto included = unit->seen_at(unit->include_location(file("a.h")));
    ZEXPECT(included.file == focus);
    ZEXPECT(range("include").begin <= included.offset);
    ZEXPECT(included.offset < range("include").end);
    ZEXPECT(!unit->imported(file("a.h")));

    ZEXPECT(unit->include_location(focus).isInvalid());
    ZEXPECT(!unit->imported(focus));
    auto definitions = unit->macro_definitions("FROM_COMMAND");
    ZASSERT(definitions.size() == 1U);
    ZEXPECT(unit->include_location(unit->file_id(definitions[0]->getDefinitionLoc())).isInvalid());
}

ZEST_CASE(Imported) {
    add_files("main.cpp", R"cpp(
#[mod.cppm]
export module mod;
export int exported();
#[main.cpp]
§(import)⟦import mod;⟧
int use = exported();
)cpp");
    ZASSERT(compile_with_modules());
    auto module = unit->file_id(declared<clang::FunctionDecl>("exported")->getLocation());
    ZEXPECT(unit->imported(module));
    auto loaded = unit->seen_at(unit->include_location(module));
    ZEXPECT(loaded.file == unit->focus_file().file());
    ZEXPECT(range("import").begin <= loaded.offset);
    ZEXPECT(loaded.offset < range("import").end);

    // A header a PCH brings in came with no import.
    Tester pch;
    pch.add_files("main.cpp", R"cpp(
#[a.h]
int header;
#[main.cpp]
#include "a.h"
int use = header;
)cpp");
    ZASSERT(pch.compile_with_pch());
    ZEXPECT(!pch.unit->imported(pch.unit->file_id(pch.declared("header")->getLocation())));
}

ZEST_CASE(ModuleNames) {
    add_focus("main.cpp", "int x;\n");
    ZASSERT(compile());
    ZEXPECT(!unit->is_named_module());
    ZEXPECT(!unit->defines_module());

    Tester part;
    part.add_focus("part.cppm", "export module app.core:part;\n");
    ZASSERT(part.compile());
    ZEXPECT(part.unit->is_named_module());
    ZEXPECT(part.unit->module_name() == "app.core:part");
    ZEXPECT(part.unit->defines_module());

    Tester detail;
    detail.add_focus("detail.cpp", "module app.core:detail;\n");
    ZASSERT(detail.compile());
    ZEXPECT(detail.unit->is_named_module());
    ZEXPECT(detail.unit->module_name() == "app.core:detail");
    ZEXPECT(detail.unit->defines_module());

    Tester impl;
    impl.add_file("app.cppm", "export module app;\n");
    impl.add_focus("impl.cpp", "module app;\n");
    ZASSERT(impl.compile_with_modules());
    ZEXPECT(impl.unit->is_named_module());
    ZEXPECT(impl.unit->module_name() == "app");
    ZEXPECT(!impl.unit->defines_module());
}

ZEST_CASE(MacroDefinitions) {
    add_files("main.cpp", R"cpp(
#[a.h]
#define LEVEL 1
#[main.cpp]
#include "a.h"
#undef LEVEL
#define LEVEL 2
int x = LEVEL;
#undef LEVEL
#define LEVEL 3
)cpp");
    ZASSERT(compile_with_pch());
    std::vector<std::string> values;
    for(const auto* definition: unit->macro_definitions("LEVEL")) {
        values.push_back(unit->token_spelling(definition->getReplacementToken(0).getLocation()));
    }
    ZEXPECT(values == std::vector<std::string>{"1", "2", "3"});
    ZEXPECT(unit->macro_definitions("ABSENT").empty());
}

ZEST_CASE(MacroInvocations) {
    add_files("main.cpp", R"cpp(
#[a.h]
#define HEADER 1
#[main.cpp]
#include "a.h"
#define ONE 1
#define ID(x) x
#define TWO (ONE + ONE)
#define EMPTY
EMPTY int a = §(a)ONE;
int b = §(b)ID(§(inner)ONE);
int c = §(c)TWO;
int d = HEADER;
int e = §(e)ID(HEADER);
)cpp");
    ZASSERT(compile());
    std::vector<std::uint32_t> offsets;
    for(auto location: unit->focus_file().macro_invocations()) {
        offsets.push_back(unit->seen_at(location).offset);
    }
    ZEXPECT(offsets == std::vector{point("a"), point("b"), point("inner"), point("c"), point("e")});
}

ZEST_CASE(TopLevelDecls) {
    Tester plain;
    plain.add_files("main.cpp", R"cpp(
#[a.h]
int header;
#[main.cpp]
int a;
#include "a.h"
void f();
struct B {};
)cpp");
    ZASSERT(plain.compile());
    ZEXPECT(plain.names(plain.unit->top_level_decls()) == std::vector<std::string>{"a", "f", "B"});

    // Nor does a header the PCH holds.
    Tester pch;
    pch.add_files("main.cpp", R"cpp(
#[a.h]
int header;
#[main.cpp]
#include "a.h"
int a;
void f();
namespace n { int b; }
struct B {};
)cpp");
    ZASSERT(pch.compile_with_pch());
    ZEXPECT(pch.names(pch.unit->top_level_decls()) == std::vector<std::string>{"a", "f", "n", "B"});

    // The class a header context opens around the text encloses it.
    ZASSERT(compile_in_context("int a;\n"));
    ZEXPECT(names(unit->top_level_decls()) == std::vector<std::string>{"S"});
}

ZEST_CASE(GlobalModuleFragmentFirst) {
    add_files("main.cpp", R"cpp(
#[a.h]
int header;
#[main.cpp]
module;
#include "a.h"
int own;
export module m;
int body;
)cpp");
    ZASSERT(compile_with_pch());
    ZEXPECT(names(unit->top_level_decls()) == std::vector<std::string>{"own", "body"});
}

ZEST_CASE(Instantiations) {
    // A class is instantiated where it is used, a function's or a variable's
    // definition at the end of the unit.
    add_focus("main.cpp", R"cpp(
template <typename T>
T twice(T value) {
    return value + value;
}

template <typename T>
struct Box {
    T value;
};

template <typename T>
T zero = T();

int four = twice(2);
Box<int> box;
long none = zero<long>;
template struct Box<char>;
)cpp");
    ZASSERT(compile());
    ZEXPECT(names(unit->instantiations()) ==
            std::vector<std::string>{"Box<int>", "Box<char>", "twice<int>", "zero<long>"});
}

ZEST_CASE(InstantiationsBehindPreamble) {
    add_file("show.h", R"cpp(
#pragma once
template <typename T>
struct Box {
    T value;
};

inline Box<int> boxed;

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
)cpp");
    // Where the preamble ends show<app::Point> finds no describe: the PCH
    // leaves its body pending.
    add_focus("main.cpp", R"cpp(
#include "show.h"

namespace app {
void describe(Point) {}
}  // namespace app
)cpp");
    ZASSERT(compile_with_pch());
    ZEXPECT(collect_errors(*unit).empty());
    ZEXPECT(names(unit->instantiations()) == std::vector<std::string>{"show<app::Point>"});
}

ZEST_CASE(InstantiationsPerKind) {
    llvm::StringRef text = R"cpp(#include "box.h"
Box<int> box;
int x = bo;
)cpp";
    add_file("box.h", R"cpp(
template <typename T>
struct Box {
    T value;
};

inline Box<long> boxed;
)cpp");
    add_focus("main.cpp", text);
    ZASSERT(compile());
    ZEXPECT(!unit->instantiations().empty());

    prepare();
    params.input.add_focus(TestVFS::path("main.cpp"), text);
    params.kind = CompilationKind::Completion;
    params.completion = {
        .offset = static_cast<std::uint32_t>(text.find("bo;") + 2),
        .consumer =
            [](CompilationUnit&) {
                return std::make_unique<clang::PrintingCodeCompleteConsumer>(
                    clang::CodeCompleteOptions(),
                    llvm::nulls());
            },
    };
    ZASSERT(try_compile());
    ZEXPECT(unit->instantiations().empty());

    prepare();
    params.kind = CompilationKind::Preamble;
    params.output_file = precompiled_path("pch");
    params.input.add_remapped_file(TestVFS::path("main.cpp"), text, preamble_bound(text));
    auto preamble = clice::compile(std::move(params));
    ZASSERT(preamble->has_output());
    // A preamble's index holds what its PCH instantiates.
    ZEXPECT(!preamble->instantiations().empty());
}

ZEST_CASE(Keywords) {
    auto keyword = [](CompilationUnit& unit, llvm::StringRef word, clang::tok::TokenKind kind) {
        auto& table = unit.keywords();
        auto found = table.find(word);
        return found != table.end() && found->getValue()->getTokenID() == kind;
    };

    // The suite's commands carry -fms-extensions.
    add_focus("main.cpp", "class Widget {};\n");
    ZASSERT(compile());
    ZEXPECT(keyword(*unit, "class", clang::tok::kw_class));
    ZEXPECT(keyword(*unit, "__declspec", clang::tok::kw___declspec));
    auto focus = unit->focus_file();
    ZEXPECT(focus.kind(focus.lexical().tokens[0]) == clang::tok::kw_class);
    ZEXPECT(focus.kind(focus.lexical().tokens[1]) == clang::tok::identifier);

    Tester c;
    c.add_focus("main.c", "int class;\n");
    c.prepare("-std=c17");
    std::erase(c.params.input.arguments, "-fms-extensions");
    ZASSERT(c.try_compile());
    ZEXPECT(!keyword(*c.unit, "class", clang::tok::kw_class));
    ZEXPECT(!keyword(*c.unit, "__declspec", clang::tok::kw___declspec));
    auto c_focus = c.unit->focus_file();
    ZEXPECT(c_focus.kind(c_focus.lexical().tokens[1]) == clang::tok::identifier);
}

ZEST_CASE(DerivedOnce) {
    add_focus("main.cpp", "int first;\n");
    ZASSERT(compile());
    Reader::built = 0;
    auto& reader = unit->get<Reader>();
    ZEXPECT(&unit->get<Reader>() == &reader);
    ZEXPECT(Reader::built == 1);

    // Released with the unit, while the AST it reads is still there.
    unit.reset();
    ZEXPECT(Reader::released == "first");
}

ZEST_CASE(ParsedByPCH) {
    llvm::StringRef files = R"cpp(
#[a.h]
int header;
#[main.cpp]
#include "a.h"
#define VALUE 1
int value = VALUE;
)cpp";
    add_files("main.cpp", files);
    ZASSERT(compile_with_pch());
    auto focus = unit->focus_file();
    auto definitions = unit->macro_definitions("VALUE");
    ZASSERT(definitions.size() == 1U);
    ZEXPECT(focus.parsed_by_pch(definitions[0]->getDefinitionLoc()));
    // `1` is written in the preamble and seen past it, where VALUE is.
    ZEXPECT(!focus.parsed_by_pch(declared("value")->getInit()->getBeginLoc()));
    ZEXPECT(!focus.parsed_by_pch(declared("value")->getLocation()));
    auto header = declared("header")->getLocation();
    ZEXPECT(!focus.parsed_by_pch(header));
    ZEXPECT(!focus.contains(unit->file_id(header)));

    Tester plain;
    plain.add_files("main.cpp", files);
    ZASSERT(plain.compile());
    definitions = plain.unit->macro_definitions("VALUE");
    ZASSERT(definitions.size() == 1U);
    ZEXPECT(!plain.unit->focus_file().parsed_by_pch(definitions[0]->getDefinitionLoc()));
}

ZEST_CASE(IdentityPlaceAndSpelling) {
    std::string disk =
        "// \xd6\xd0\xce\xc4\n"
        "#define MSG \"\xd6\xd0\\\n\xce\xc4\"\n"
        "enum { BEFORE = 1 };\n"
        "int tail = 0;\n";
    llvm::StringRef utf8 = R"src(// 中文
#define MSG "中\
文"
enum { BEFORE = 1 };
int tail = 0;
)src";
    llvm::StringRef edited_utf8 = R"src(// 中文
#define MSG "中\
文"
enum { BEFORE = 1 };
int edited = 1;
enum { AFTER = 2 };
)src";

    add_focus("legacy.h", disk);
    prepare();
    params.input.add_focus(TestVFS::path("legacy.h"), utf8);
    ZASSERT(try_compile());

    auto before_offset = static_cast<std::uint32_t>(utf8.find("enum { BEFORE"));
    auto before_disk = static_cast<std::uint32_t>(disk.find("enum { BEFORE"));
    auto place = unit->identity_place({unit->focus_file().file(), before_offset});
    ZASSERT(place.has_value());
    ZEXPECT(place->mapped);
    ZEXPECT(place->offset == before_disk);

    auto defs = unit->macro_definitions("MSG");
    ZASSERT(defs.size() == 1U);
    ZASSERT(defs[0]->tokens().size() == 1U);
    ZEXPECT(unit->identity_spelling(defs[0]->tokens().front()) == "\"\xd6\xd0\xce\xc4\"");

    Tester edited;
    edited.add_focus("legacy.h", disk);
    edited.prepare();
    edited.params.input.add_focus(TestVFS::path("legacy.h"), edited_utf8);
    ZASSERT(edited.try_compile());

    auto after_offset = static_cast<std::uint32_t>(edited_utf8.find("enum { AFTER"));
    auto after_place =
        edited.unit->identity_place({edited.unit->focus_file().file(), after_offset});
    ZASSERT(after_place.has_value());
    ZEXPECT(!after_place->mapped);
    ZEXPECT(after_place->offset == after_offset);
}

ZEST_CASE(DepsCaptureSymlinkAliasAndVfsOverlay) {
    TempDir tmp;
    tmp.touch("lib1.h", "inline int get() { return 1; }\n");
    tmp.mkdir("virtual");
    ZASSERT(!fs::create_symlink(tmp.path("lib1.h"), tmp.path("virtual/public.h")));
    tmp.touch("overlay_real.h", "inline int from_overlay() { return 42; }\n");
    auto slash = [](std::string p) {
        path::to_slash(p);
        return p;
    };
    std::string overlay_yaml = std::format(
        R"({{
  "version": 0,
  "roots": [
    {{
      "name": "{}",
      "type": "directory",
      "contents": [
        {{
          "name": "virt_overlay.h",
          "type": "file",
          "external-contents": "{}"
        }}
      ]
    }}
  ]
}}
)",
        slash(tmp.path("vdir")),
        slash(tmp.path("overlay_real.h")));
    tmp.touch("overlay.yaml", overlay_yaml);
    tmp.touch(
        "main.cpp",
        "#include \"public.h\"\n#include \"virt_overlay.h\"\nint main() { return get() + from_overlay(); }\n");

    prepare();
    params.input.vfs = llvm::makeIntrusiveRefCnt<vfs::View>();
    params.input.directory = tmp.root;
    params.input.arguments = {"clang++",
                              "-std=c++20",
                              "-I",
                              tmp.path("virtual"),
                              "-I",
                              tmp.path("vdir"),
                              "-ivfsoverlay",
                              tmp.path("overlay.yaml"),
                              "-fsyntax-only",
                              tmp.path("main.cpp")};
    ZASSERT(try_compile());

    auto deps = unit->deps();
    auto lib1_canon = CanonicalPath(Spelling::absolute(tmp.path("lib1.h"))).str();
    auto link_spelled = Spelling::absolute(tmp.path("virtual/public.h")).str();
    auto overlay_canon = CanonicalPath(Spelling::absolute(tmp.path("overlay.yaml"))).str();
    auto overlay_real_canon = CanonicalPath(Spelling::absolute(tmp.path("overlay_real.h"))).str();

    ZEXPECT(ranges::any_of(deps, [&](const ReportedInput& dep) {
        return dep.path == lib1_canon && dep.accessed == link_spelled && dep.hash != 0;
    }));
    ZEXPECT(ranges::any_of(deps, [&](const ReportedInput& dep) {
        return dep.path == overlay_canon && !dep.absent &&
               dep.hash == vfs::content_hash(overlay_yaml);
    }));
    ZEXPECT(ranges::any_of(deps, [&](const ReportedInput& dep) {
        return dep.path == overlay_real_canon && dep.accessed.empty() && dep.hash != 0;
    }));
}

};  // ZEST_SUITE(CompilationUnit)

}  // namespace

}  // namespace clice::testing
