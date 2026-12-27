module;

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

module clice;

import :unittests.utils.temp_dir;
import :unittests.utils;
import :vfs.file_table;
import :vfs.path;

namespace clice::testing {

namespace {

vfs::Stamp stamp_of(llvm::StringRef path) {
    auto status = fs::status(path);
    ZEXPECT(status);
    return status ? vfs::Stamp::of(*status) : vfs::Stamp{};
}

ZEST_SUITE(FileTable) {

ZEST_CASE(HardlinksReadApart) {
    // Two spellings hardlinked to one file are two files: a read through
    // one never confirms the other.
    TempDir tmp;
    tmp.touch("a.h", "int shared();\n");
    auto a = tmp.path("a.h");
    auto b = tmp.path("b.h");
    ZASSERT(!fs::create_hard_link(a, b));
    age_file(a);

    FileTable pool;
    auto a_id = pool.intern(Spelling::absolute(a));
    auto b_id = pool.intern(Spelling::absolute(b));
    ZASSERT(a_id != b_id);
    ZASSERT(pool.disk.read(a_id));

    auto stamp = stamp_of(b);
    ZASSERT(pool.disk.cached_hash(a_id, stamp));
    ZASSERT(!pool.disk.cached_hash(b_id, stamp).has_value());
    ZASSERT(pool.disk.read(b_id));
    ZASSERT(pool.disk.cached_hash(b_id, stamp));
}

ZEST_CASE(RenameSaveReads) {
    // An editor-style save (write tmp, rename over) replaces the file.
    // The forged size and mtime match the old pair: the file ID and change
    // time in the stamp keep it from confirming the new bytes.
    TempDir tmp;
    tmp.touch("f.h", "int v1();\n");
    auto f = tmp.path("f.h");
    age_file(f);

    FileTable pool;
    auto fid = pool.intern(Spelling::absolute(f));
    auto first = pool.disk.read(fid);
    ZASSERT(first);

    tmp.touch("f.h.tmp", "int v2();\n");
    ZASSERT(!fs::rename(tmp.path("f.h.tmp"), f));
    ZEXPECT(set_file_mtime(f, first->stamp.mtime_ns));

    auto stamp = stamp_of(f);
    ZASSERT(stamp.size == first->stamp.size);
    ZASSERT(stamp.mtime_ns == first->stamp.mtime_ns);
    ZASSERT(!pool.disk.cached_hash(fid, stamp).has_value());

    auto reread = pool.disk.read(fid);
    ZASSERT(reread);
    ZASSERT(reread->hash != first->hash);
    ZASSERT(pool.disk.cached_hash(fid, reread->stamp));
}

ZEST_CASE(FastPathChecksIdentity) {
    // The file's stat fast path must not survive a rename-over that
    // forges the same size and mtime: the inode changed, and the session
    // knows this fid's identity.
    TempDir tmp;
    tmp.touch("f.h", "int v1();\n");
    auto f = tmp.path("f.h");
    age_file(f);

    FileTable pool;
    auto fid = pool.intern(Spelling::absolute(f));
    auto read = pool.disk.read(fid);
    ZASSERT(read);
    auto vid = pool.intern_version(fid, read->hash);
    ZASSERT(pool.disk.cached_hash(fid, read->stamp));

    tmp.touch("f.h.tmp", "int v2();\n");
    ZASSERT(!fs::rename(tmp.path("f.h.tmp"), f));
    ZEXPECT(set_file_mtime(f, read->stamp.mtime_ns));

    ZASSERT(pool.check_version(vid) == vfs::DiskState::CheckResult::Stale);
}

ZEST_CASE(PairNeedsSameFile) {
    // A pair answers only the stamp it was read under: a status carrying
    // another file ID (a same-stat replace) must read, even when size and
    // times match.
    TempDir tmp;
    tmp.touch("f.h", "int v1();\n");
    auto f = tmp.path("f.h");
    age_file(f);

    FileTable pool;
    auto fid = pool.intern(Spelling::absolute(f));
    auto read = pool.disk.read(fid);
    ZASSERT(read);
    auto other = read->stamp;
    other.id.device += 1;
    other.id.file += 1;
    ZASSERT(!pool.disk.cached_hash(fid, other).has_value());
}

#ifndef _WIN32
ZEST_CASE(SymlinkShownAsSpelled) {
    // A file is its resolved path; results name it the way the user does:
    // the open document's spelling, else the workspace root's — not the
    // spelling an include lookup reached it by while the file lies in a
    // folder.
    TempDir tmp;
    tmp.touch("real/a.h", "");
    ZASSERT(::symlink(tmp.path("real").c_str(), tmp.path("link").c_str()) == 0);
    auto real = CanonicalPath(Spelling::absolute(tmp.path("real/a.h")));
    auto link = tmp.path("link/a.h");

    FileTable pool;
    auto fid = pool.intern_spelling(Spelling::absolute(link)).first;
    ZASSERT(pool.intern(real) == fid);
    ZASSERT(pool.resolve(fid) == real);
    ZASSERT(pool.display(fid) == llvm::StringRef(real));

    pool.spell_root(Spelling::absolute(tmp.path("link")));
    ZASSERT(pool.display(fid) == link);

    pool.show_as(fid, real);
    ZASSERT(pool.display(fid) == llvm::StringRef(real));
    pool.unshow(fid);
    ZASSERT(pool.display(fid) == link);

    pool.unspell_root(Spelling::absolute(tmp.path("link")));
    ZASSERT(pool.display(fid) == llvm::StringRef(real));
}

ZEST_CASE(LinkedInFromOutside) {
    // A folder links in shared sources from outside it: they show through
    // the link the build names them by, while a file the folder holds
    // shows by its own path whatever link the build went through.
    TempDir tmp;
    tmp.touch("source/app.c", "");
    tmp.mkdir("source/build");
    tmp.touch("ws/main.c", "");
    ZASSERT(::symlink(tmp.path("source").c_str(), tmp.path("ws/shared").c_str()) == 0);
    ZASSERT(::symlink(tmp.path("ws").c_str(), tmp.path("exec").c_str()) == 0);

    FileTable pool;
    pool.spell_root(Spelling::absolute(tmp.path("ws")));
    auto app = pool.intern_spelling(Spelling::absolute(tmp.path("ws/shared/build/../app.c"))).first;
    auto own = pool.intern_spelling(Spelling::absolute(tmp.path("exec/main.c"))).first;
    ZEXPECT(pool.display(app) == tmp.path("ws/shared/app.c"));
    ZEXPECT(pool.display(own) == tmp.path("ws/main.c"));

    // `..` right after the link climbs out of its target, not out of the
    // folder: the folded text would name another file.
    tmp.touch("lib.c", "");
    auto beside = pool.intern_spelling(Spelling::absolute(tmp.path("ws/shared/../lib.c"))).first;
    ZEXPECT(pool.display(beside) == pool.resolve(beside).str());

    FileTable outside;
    auto alone = outside.intern_spelling(Spelling::absolute(tmp.path("ws/shared/app.c"))).first;
    ZEXPECT(outside.display(alone) == outside.resolve(alone).str());
}

ZEST_CASE(RootClimbPastSymlink) {
    // A folder spelled with `..` shows without the climb while the folded
    // text names the same directory, under the symlink it went through;
    // a climb out of a symlinked directory lands elsewhere than its text
    // says, and the folder shows by its identity.
    TempDir tmp;
    tmp.touch("real/proj/inc/h.h", "");
    tmp.mkdir("real/proj/build");
    tmp.mkdir("other");
    ZASSERT(::symlink(tmp.path("real").c_str(), tmp.path("link").c_str()) == 0);
    ZASSERT(::symlink(tmp.path("real/proj/build").c_str(), tmp.path("other/build").c_str()) == 0);
    auto header = Spelling::absolute(tmp.path("real/proj/inc/h.h"));

    FileTable through;
    through.spell_root(Spelling::absolute(tmp.path("link/proj/build/..")));
    ZASSERT(through.display(through.intern(header)) == tmp.path("link/proj/inc/h.h"));

    FileTable out;
    out.spell_root(Spelling::absolute(tmp.path("other/build/..")));
    auto fid = out.intern(header);
    ZASSERT(out.display(fid) == out.resolve(fid).str());
}
#endif

ZEST_CASE(FreshReadNotConfirmed) {
    // A check that reads a just-written file gets the right result but
    // must not keep the stat as the fast path: on a coarse-mtime
    // filesystem a same-tick write could later forge it.
    TempDir tmp;
    tmp.touch("f.h", "int fresh();\n");
    auto f = tmp.path("f.h");

    FileTable pool;
    auto fid = pool.intern(Spelling::absolute(f));
    auto read = pool.disk.read(fid);
    ZASSERT(read);
    auto vid = pool.intern_version(fid, read->hash);

    ZASSERT(pool.check_version(vid) == vfs::DiskState::CheckResult::Fresh);
    ZASSERT(!pool.disk.cached_hash(fid, read->stamp).has_value());
}

ZEST_CASE(ReadHashesBytes) {
    // A file saved with a UTF-8 byte order mark reads as the text an editor
    // sends, and its hash is of the bytes: a mark gained or lost is a
    // change.
    TempDir tmp;
    tmp.touch("bom.h", "\xEF\xBB\xBFint x;\n");
    auto observed = vfs::read_observed(tmp.path("bom.h"));
    ZASSERT(observed);
    ZASSERT(observed->text == "int x;\n");
    ZASSERT(observed->obs.hash == vfs::content_hash("\xEF\xBB\xBFint x;\n"));
}

ZEST_CASE(CompileFSKeepsBom) {
    // The compile's file system serves a source as the compiler reads it,
    // the mark kept, its stat agreeing on the size as clang checks.
    TempDir tmp;
    tmp.touch("bom.h", "\xEF\xBB\xBFint x;\n");
    auto path = tmp.path("bom.h");
    vfs::View view;
    auto status = view.status(path);
    ZASSERT(bool(status));
    ZASSERT(status->getSize() == 10u);
    auto file = view.openFileForRead(path);
    ZASSERT(bool(file));
    auto buffer = (*file)->getBuffer(path, -1, true, false);
    ZASSERT(bool(buffer));
    ZASSERT((*buffer)->getBuffer() == "\xEF\xBB\xBFint x;\n");
    ZASSERT(*(*buffer)->getBufferEnd() == '\0');
    ZASSERT((*file)->status()->getSize() == 10u);
}

ZEST_CASE(BinaryReadKeepsBom) {
    // A binary read (`#embed` data, PCH and PCM files) serves the bytes too.
    TempDir tmp;
    tmp.touch("data.bin",
              "\xEF\xBB\xBF"
              "AB");
    auto path = tmp.path("data.bin");
    vfs::View view;
    auto file = view.openFileForReadBinary(path);
    ZASSERT(bool(file));
    ZASSERT((*file)->status()->getSize() == 5u);
    auto buffer = (*file)->getBuffer(path, -1, true, false);
    ZASSERT(bool(buffer));
    ZASSERT((*buffer)->getBuffer() ==
            "\xEF\xBB\xBF"
            "AB");
}

ZEST_CASE(ReadModesServeBom) {
    TempDir tmp;
    tmp.touch("bom.txt",
              "\xEF\xBB\xBF"
              "AB");
    auto path = tmp.path("bom.txt");
    ZASSERT(vfs::read_text(path).value_or("") == "AB");
    ZASSERT(read_file(path).value_or("") ==
            "\xEF\xBB\xBF"
            "AB");
    auto mapped = fs::File::open(path).and_then(fs::Mapping::map);
    ZASSERT(mapped);
    ZASSERT(mapped->bytes() ==
            "\xEF\xBB\xBF"
            "AB");
}

ZEST_CASE(WriteKeepsBom) {
    TempDir tmp;
    auto path = tmp.path("bom.h");
    ZASSERT(vfs::write_text(path, "int y;\n", true).has_value());
    ZASSERT(read_file(path).value_or("") == "\xEF\xBB\xBFint y;\n");
    ZASSERT(vfs::starts_with_bom(path) == true);
    ZASSERT(vfs::write_text(path, "int z;\n", false).has_value());
    ZASSERT(read_file(path).value_or("") == "int z;\n");
    ZASSERT(vfs::starts_with_bom(path) == false);
    ZASSERT(!vfs::starts_with_bom(tmp.path("missing.h")).has_value());
}

ZEST_CASE(ListingKnowsDirectories) {
    // Include completion tells directories from headers by the listing.
    TempDir tmp;
    tmp.touch("inc/a.h", "");
    tmp.touch("inc/sub/b.h", "");
#ifndef _WIN32
    ZASSERT(::symlink(tmp.path("inc/sub").c_str(), tmp.path("inc/link").c_str()) == 0);
#endif
    auto listing = vfs::list(tmp.path("inc"));
    ZASSERT(!listing->entries.lookup("a.h"));
    ZASSERT(listing->entries.lookup("sub"));
#ifndef _WIN32
    ZASSERT(listing->entries.lookup("link"));
#endif
}

ZEST_CASE(ListingSeesNewFile) {
    // An external generator dropping a header into a cached directory
    // produces no event; the directory's own mtime is the anchor that
    // makes the next operation re-list it.
    TempDir tmp;
    tmp.touch("inc/a.h", "");
    auto dir = tmp.path("inc");
    age_file(dir);
    auto aged = file_mtime_ns(dir);

    vfs::DirCache cache;
    vfs::Scope first_op(cache);
    auto& entries = first_op.list(dir);
    ZASSERT(entries.contains("a.h"));
    ZASSERT(!entries.contains("b.h"));

    tmp.touch("inc/b.h", "");
    // A second age_file() rewinds relative to now and can land on the first
    // listing's exact stamp within one coarse mtime tick, revalidating the
    // cached listing; a fixed offset keeps the stamps distinct while
    // staying outside the guard window.
    ZASSERT(set_file_mtime(dir, aged + 1'000'000'000));

    vfs::Scope second_op(cache);
    ZASSERT(second_op.list(dir).contains("b.h"));
    // The first operation keeps the listing it validated.
    ZASSERT(!entries.contains("b.h"));
}

ZEST_CASE(WarmListingReused) {
    TempDir tmp;
    tmp.touch("inc/a.h", "");
    auto dir = tmp.path("inc");
    age_file(dir);

    vfs::DirCache cache;
    {
        vfs::Scope op(cache);
        op.list(dir);
    }
    ZASSERT(cache.listings.contains(dir));
    auto kept = cache.listings.find(dir)->second;
    ZASSERT(kept->mtime_ns != 0);

    // The next operation validates by one stat and reuses the listing.
    vfs::Scope op(cache);
    ZASSERT(&op.list(dir) == kept.get());
}

ZEST_CASE(LookupSpellingNotShown) {
    // A Meson-style build reaches a header through `build/../include`: the
    // lookup keeps that spelling, the user is shown the file itself.
    TempDir tmp;
    tmp.touch("include/lib.h", "");
    tmp.mkdir("build");
    auto spelled = Spelling::absolute(tmp.path("build/../include/lib.h"));

    FileTable pool;
    auto [fid, sp] = pool.intern_spelling(spelled);
    ZASSERT(pool.spelling(sp).str() == spelled.str());
    ZASSERT(pool.spelling(fid).str() == spelled.str());
    ZASSERT(pool.display(fid) == pool.resolve(fid).str());
}

ZEST_CASE(PerOccurrenceSpellings) {
    // Distinct spellings of one file keep distinct SpellingIDs while sharing
    // one canonical Fid; canonical paths take zero alias-table entries.
    TempDir tmp;
    tmp.touch("include/lib.h", "");
    tmp.mkdir("build");
    tmp.mkdir("other");
    auto looked_up = Spelling::absolute(tmp.path("other/../include/lib.h"));
    auto entry = Spelling::absolute(tmp.path("build/../include/lib.h"));

    FileTable pool;
    auto [fid1, sp1] = pool.intern_spelling(looked_up);
    auto [fid2, sp2] = pool.intern_spelling(entry);
    auto [fid3, sp3] = pool.intern_spelling(Spelling(pool.resolve(fid1)));
    ZEXPECT(fid1 == fid2);
    ZEXPECT(fid1 == fid3);
    ZEXPECT(sp1 != sp2);
    ZEXPECT(sp1.is_alias());
    ZEXPECT(sp2.is_alias());
    ZEXPECT(!sp3.is_alias());
    ZEXPECT(pool.spelling(sp1).str() == looked_up.str());
    ZEXPECT(pool.spelling(sp2).str() == entry.str());
    ZEXPECT(pool.spelling(sp3).str() == pool.resolve(fid1).str());
}

ZEST_CASE(AliasDeletedAndRecreatedNotShadowed) {
    TempDir tmp;
    tmp.touch("lib1.h", "int a = 1;\n");
    tmp.touch("lib2.h", "int a = 2;\n");
    tmp.mkdir("virtual");
    ZASSERT(!fs::create_symlink(tmp.path("lib1.h"), tmp.path("virtual/public.h")));

    FileTable pool;
    auto link = Spelling::absolute(tmp.path("virtual/public.h"));
    auto lib1 = pool.intern(Spelling::absolute(tmp.path("lib1.h")));
    auto lib2 = pool.intern(Spelling::absolute(tmp.path("lib2.h")));
    auto [resolved1, sp] = pool.intern_spelling(link);
    ZASSERT(resolved1 == lib1);
    ZASSERT(sp.is_alias());
    pool.disk.consumed_alias(sp, lib1);

    // Delete the symlink, let DiskState observe removal, and intern while absent.
    ZASSERT(fs::remove(tmp.path("virtual/public.h")));
    pool.disk.look_aliases({sp});
    auto missing_fid = pool.intern(link);
    ZEXPECT(missing_fid != lib1);

    // Recreate pointing at lib2.h: alias must not be shadowed by missing_fid.
    ZASSERT(!fs::create_symlink(tmp.path("lib2.h"), tmp.path("virtual/public.h")));
    auto [resolved2, sp2] = pool.intern_spelling(link);
    ZEXPECT(sp2 == sp);
    ZEXPECT(resolved2 == lib2);
}

ZEST_CASE(RootDotDotFolded) {
    // `--workspace ..` run in the build directory names its parent.
    TempDir tmp;
    tmp.touch("proj/inc/h.h", "");
    tmp.mkdir("proj/build");

    FileTable pool;
    pool.spell_root(Spelling::absolute(tmp.path("proj/build/..")));
    auto fid = pool.intern(Spelling::absolute(tmp.path("proj/inc/h.h")));
    ZASSERT(pool.display(fid) == pool.resolve(fid).str());
}

ZEST_CASE(CanonicalSpelling) {
    auto canon = [](std::string s) {
        path::canonicalize(s);
        return s;
    };
#ifdef _WIN32
    ZEXPECT(canon(R"(D:\ws\x.h)") == "d:/ws/x.h");
#else
    ZEXPECT(canon(R"(D:\ws\x.h)") == R"(D:\ws\x.h)");
#endif
    ZEXPECT(canon("d:/ws/x.h") == "d:/ws/x.h");
    ZEXPECT(canon("/usr/X.h") == "/usr/X.h");
}

ZEST_CASE(PortableNames) {
    // Under the workspace a path is named relative to it, anywhere else it
    // keeps its own name; a name reads back in whichever checkout holds it.
    llvm::SmallString<64> storage;
    ZEXPECT(path::portable("/w/src/a.cpp", "/w", storage) == "${workspace}/src/a.cpp");
    ZEXPECT(path::portable("/w", "/w", storage) == "${workspace}");
    ZEXPECT(path::portable("/a.cpp", "/", storage) == "${workspace}/a.cpp");
    ZEXPECT(path::portable("/wx/a.cpp", "/w", storage) == "/wx/a.cpp");
    ZEXPECT(path::portable("/w/a.cpp", "", storage) == "/w/a.cpp");

    ZEXPECT(path::local("${workspace}/src/a.cpp", "/moved", storage) == "/moved/src/a.cpp");
    ZEXPECT(path::local("${workspace}", "/moved", storage) == "/moved");
    ZEXPECT(path::local("${workspace}/a.cpp", "/", storage) == "/a.cpp");
    ZEXPECT(path::local("/wx/a.cpp", "/moved", storage) == "/wx/a.cpp");
}

#ifdef _WIN32
ZEST_CASE(WindowsSpellingsCollapse) {
    // VS Code sends lowercase drive URIs while the CDB and clang report
    // uppercase; on Windows every spelling of one file interns to one ID
    // and resolves to the client-facing form, or every CDB lookup misses
    // and compiles fall back to guessed commands.
    FileTable pool;
    ZEXPECT(pool.intern(Spelling::absolute("c:/a/b.h")) ==
            pool.intern(Spelling::absolute(R"(C:\a\b.h)")));
    ZEXPECT(pool.resolve(pool.intern(Spelling::absolute("C:/a/b.h"))).str() == "c:/a/b.h");
    ZEXPECT(pool.find(Spelling::absolute(R"(c:\a\b.h)")) ==
            pool.find(Spelling::absolute("C:/a/b.h")));
}

ZEST_CASE(ClientDriveCaseShown) {
    // Qt Creator writes the drive in upper case and keys a document's
    // version by its path, case and all: the URIs going back to it name the
    // open document, and the files under its folder, in its case.
    TempDir tmp;
    tmp.touch("ws/main.cpp", "");
    tmp.touch("ws/inc/h.h", "");
    auto upper = [&](llvm::StringRef rel) {
        auto path = Spelling::absolute(tmp.path(rel)).str();
        path[0] = llvm::toUpper(path[0]);
        return path;
    };
    FileTable pool;
    pool.spell_root(upper("ws"));
    auto main = pool.intern(Spelling::absolute(upper("ws/main.cpp")));
    pool.show_as(main, upper("ws/main.cpp"));
    auto header = pool.intern(Spelling::absolute(tmp.path("ws/inc/h.h")));
    ZEXPECT(pool.display(main) == upper("ws/main.cpp"));
    ZEXPECT(pool.display(header) == upper("ws/inc/h.h"));
}

ZEST_CASE(DriveRootSpelled) {
    // A subst drive opened at its root: the folder's spelling ends in its
    // separator, and the rest of a path joins it without a second one.
    TempDir tmp;
    tmp.touch("inc/h.h", "");
    auto taken = ::GetLogicalDrives();
    auto letter = 'Z';
    while(letter > 'D' && (taken & (1u << (letter - 'A')))) {
        letter -= 1;
    }
    ZASSERT(letter > 'D');
    std::wstring device{static_cast<wchar_t>(letter), L':'};
    std::wstring target;
    ZASSERT(llvm::ConvertUTF8toWide(tmp.root, target));
    ZASSERT(::DefineDosDeviceW(0, device.c_str(), target.c_str()));
    auto undefine = llvm::make_scope_exit(
        [&] { ::DefineDosDeviceW(DDD_REMOVE_DEFINITION, device.c_str(), nullptr); });
    std::string drive{static_cast<char>(llvm::toLower(letter)), ':', '/'};

    FileTable pool;
    pool.spell_root(Spelling::absolute(drive));
    auto fid = pool.intern(Spelling::absolute(tmp.path("inc/h.h")));
    ZASSERT(pool.display(fid) == drive + "inc/h.h");
}

ZEST_CASE(WindowsCaseVariantsMerge) {
    // The worker names a file by the OS's final name for it, in on-disk
    // case; a spelling in another case interning to a second fid splits
    // the file's dependencies and index between the two.
    TempDir tmp;
    tmp.touch("Real/File.h", "");
    FileTable pool;
    auto fid = pool.intern(Spelling::absolute(tmp.path("real/file.H")));
    ZEXPECT(pool.intern(Spelling::absolute(tmp.path("Real/File.h"))) == fid);
    ZEXPECT(llvm::StringRef(pool.resolve(fid)).ends_with("/Real/File.h"));
}

ZEST_CASE(LongPathCaseMerges) {
    // Past MAX_PATH the OS opens a path only with the `\\?\` prefix;
    // without it the identity falls back to the spelling's own case.
    TempDir tmp;
    std::string deep;
    for(int i = 0; i < 6; i += 1) {
        deep += std::string(50, static_cast<char>('a' + i)) + "/";
    }
    tmp.touch(deep + "Real/File.h", "");
    ZASSERT(tmp.path(deep + "Real/File.h").size() > MAX_PATH);
    FileTable pool;
    auto fid = pool.intern(Spelling::absolute(tmp.path(deep + "real/file.H")));
    ZEXPECT(pool.intern(Spelling::absolute(tmp.path(deep + "Real/File.h"))) == fid);
    ZEXPECT(llvm::StringRef(pool.resolve(fid)).ends_with("/Real/File.h"));
}
#else
ZEST_CASE(PosixBytesPreserved) {
    // '\' and "C:" are ordinary filename characters on POSIX; identity is
    // the raw bytes and the Windows rewrite must not touch them.
    FileTable pool;
    ZEXPECT(pool.intern(Spelling::absolute(R"(/w/a\b)")) !=
            pool.intern(Spelling::absolute("/w/a/b")));
    ZEXPECT(pool.intern(Spelling::absolute("/w/C:/x.h")) !=
            pool.intern(Spelling::absolute("/w/c:/x.h")));
    ZEXPECT(pool.intern(Spelling::absolute("/c/x.h")) != pool.intern(Spelling::absolute("/C/x.h")));
    ZEXPECT(pool.resolve(pool.intern(Spelling::absolute(R"(/w/a\b)"))).str() == R"(/w/a\b)");
}
#endif

};  // ZEST_SUITE(FileTable)

}  // namespace

}  // namespace clice::testing
