module clice;

import :feature.navigation;
import :index.indexing;
import :index.project_index;
import :index.symbol;
import :semantic.symbol;
import :server.served_project;
import :support.text;
import :unittests.server.served_project_fixture;
import :unittests.utils.index_query_tester;
import :unittests.utils.tester;
import :vfs.file_system;
import :vfs.ids;

namespace clice::testing {
namespace {

ZEST_SUITE(IndexQuery, IndexQueryTester) {

ZEST_CASE(DefinitionAcrossFiles) {
    add_file("header.h", R"(
        struct §(def)⟦§(def)Widget⟧ { int value; };
    )");
    add_focus("main.cpp", R"(
        #include "header.h"
        §(use)⟦§(use)Widget⟧ instance;
    )");
    index_workspace();

    auto hit_offset = point("use");
    index::SymbolHash symbol = 0;
    project.index.shard(focus_id)->occurrences_at(hit_offset, [&](const index::Occurrence& o) {
        symbol = o.target;
        return false;
    });
    ZASSERT(symbol != 0);

    auto site = query().first_site(symbol, Fid{}, RelationKind::Definition);
    ZASSERT(site);
    ZASSERT(site->path.ends_with("header.h"));
}

ZEST_CASE(ReferencesAcrossFiles) {
    add_file("header.h", R"(
        int shared_fn();
    )");
    add_focus("main.cpp", R"(
        #include "header.h"
        int call() { return §(use)⟦§(use)shared_fn⟧(); }
    )");
    index_workspace();

    index::SymbolHash symbol = 0;
    project.index.shard(focus_id)->occurrences_at(point("use"), [&](const index::Occurrence& o) {
        symbol = o.target;
        return false;
    });
    ZASSERT(symbol != 0);

    auto references = query().sites(symbol, Fid{}, RelationKind::Reference);
    ZASSERT(!references.empty());
}

ZEST_CASE(LocalSymbolName) {
    add_focus("main.cpp", R"(
        static int §(local)⟦§(local)hidden⟧() { return 1; }
        int use() { return hidden(); }
    )");
    index_workspace();

    index::SymbolHash symbol = 0;
    project.index.shard(focus_id)->occurrences_at(point("local"), [&](const index::Occurrence& o) {
        symbol = o.target;
        return false;
    });
    ZASSERT(symbol != 0);

    // TU-local names have no symbol record: the anchor's shard names them.
    auto info = query().symbol_info(symbol, focus_id);
    ZASSERT(info);
    ZASSERT(info->name == "hidden");
}

ZEST_CASE(ShardServesOpenSession) {
    add_file("header.h", R"(
        struct §(def)⟦§(def)Widget⟧ { int value; };
    )");
    add_focus("main.cpp", R"(
        #include "header.h"
        §(use)⟦§(use)Widget⟧ instance;
    )");
    index_workspace();

    // Open the document with exactly the indexed content and never
    // compile it: freshness clause 4 serves it from its shard.
    auto session =
        fx.open(project.file_table.resolve(focus_id), unit->focus_file().content().str(), 1);
    ZASSERT(!fx.served->index_current(session->path_id));

    auto cursor = query().symbol_at(focus_id, point("use"));
    ZASSERT(cursor);
    auto sites = feature::definition(query(), *cursor);
    ZASSERT(!sites.empty());
    ZASSERT(sites.front().path.ends_with("header.h"));
}

ZEST_CASE(DivergedBufferWithdrawsShard) {
    add_focus("main.cpp", R"(
        int stale_fn() { return 1; }
        int use() { return §(use)⟦§(use)stale_fn⟧(); }
    )");
    index_workspace();

    auto edited = unit->focus_file().content().str() + "// edited\n";
    auto session = fx.open(project.file_table.resolve(focus_id), edited, 1);

    // The buffer no longer matches the shard's content: the shard withdraws
    // and the un-compiled session resolves nothing.
    ZASSERT(!query().serving(focus_id).has_value());
    ZASSERT(!query().symbol_at(focus_id, point("use")).has_value());
}

ZEST_CASE(HeaderEdgesFromHost) {
    add_file("inner.h", R"(
        int inner_value();
    )");
    add_file("header.h", R"(
        #include "inner.h"
        struct Widget { int value; };
    )");
    add_focus("main.cpp", R"(
        #include "header.h"
        Widget instance;
    )");
    index_workspace();

    // The header has no manifest of its own; its directive is a node of
    // the host TU's manifest hanging off the header's node.
    auto session = fx.open(project.file_table.resolve(header_id),
                           sources.all_files.lookup("header.h").content,
                           1);
    auto edges = query().project().resolved_links(session->path_id);
    ZASSERT(edges.size() == std::size_t(1));
    ZASSERT(llvm::StringRef(edges[0].target).ends_with("inner.h"));

    // The TU's own manifest still answers for the TU itself.
    auto focus_session =
        fx.open(project.file_table.resolve(focus_id), unit->focus_file().content().str(), 1);
    auto focus_edges = query().project().resolved_links(focus_session->path_id);
    ZASSERT(focus_edges.size() == std::size_t(1));
    ZASSERT(llvm::StringRef(focus_edges[0].target).ends_with("header.h"));
}

ZEST_CASE(StaleContributionSuppressed) {
    add_focus("main.cpp", R"(
        int stale_fn() { return 1; }
        int use() { return §(use)⟦§(use)stale_fn⟧(); }
    )");
    index_workspace();

    index::SymbolHash symbol = 0;
    project.index.shard(focus_id)->occurrences_at(point("use"), [&](const index::Occurrence& o) {
        symbol = o.target;
        return false;
    });
    ZASSERT(!query().sites(symbol, Fid{}, RelationKind::Reference).empty());

    // Entries of text the disk no longer holds point nowhere: the file's
    // contribution disappears from cross-file results until its index
    // describes the disk again.
    project.file_table.disk.observe(focus_id, DiskObservation{.hash = 1});
    ZASSERT(query().sites(symbol, Fid{}, RelationKind::Reference).empty());
}

ZEST_CASE(UndefinedBesideStaleUse) {
    add_file("header.h", R"(
        int external();
    )");
    add_focus("main.cpp", R"(
        #include "header.h"
        int use() { return external(); }
    )");
    index_workspace();

    // A file using the symbol moved on; nothing defines the symbol, so the
    // declaration still places it.
    project.file_table.disk.observe(focus_id, DiskObservation{.hash = 1});
    auto results = search("external");
    ZASSERT(results.size() == 1U);
    ZASSERT(results.front().site.path.ends_with("header.h"));
}

ZEST_CASE(DeletedDefinitionFallsBack) {
    llvm::StringRef header = R"(
        int removed();
    )";
    add_file("header.h", header);
    add_focus("main.cpp", R"(
        #include "header.h"
        int removed() { return 0; }
    )");
    index_workspace();

    Tester user;
    user.add_file("header.h", header);
    user.add_focus("use.cpp", R"(
        #include "header.h"
        int use() { return removed(); }
    )");
    index_workspace(user);
    auto use_id = focus_id;

    // The table keeps the definition the first unit reported; the shards
    // no longer hold it, so the declaration places the symbol — a file
    // that only used it moving on changes nothing.
    Tester edited;
    edited.add_file("header.h", header);
    edited.add_focus("main.cpp", R"(
        #include "header.h"
        int kept() { return removed(); }
    )");
    index_workspace(edited);
    project.file_table.disk.observe(use_id, DiskObservation{.hash = 1});

    auto results = search("removed");
    ZASSERT(results.size() == 1U);
    ZASSERT(results.front().site.path.ends_with("header.h"));
}

ZEST_CASE(MacroPrefersAnchorFile) {
    add_file("a.h", R"(
        #define SHARED 1
        inline int from_a() { return SHARED; }
    )");
    add_focus("a.cpp", R"(
        #include "a.h"
        int run_a() { return §(use_tu)SHARED; }
    )");
    index_workspace();
    auto a_cpp_id = focus_id;
    auto a_h_id = project.file_table.intern(Spelling::absolute(TestVFS::path("a.h")));

    Tester other;
    other.add_file("b.h", R"(
        #define SHARED 1
        inline int from_b() { return SHARED; }
    )");
    other.add_focus("b.cpp", R"(
        #include "b.h"
        int run_b() { return SHARED; }
    )");
    index_workspace(other);

    auto cursor_tu = query().symbol_at(a_cpp_id, point("use_tu"));
    ZASSERT(cursor_tu);
    ZASSERT(cursor_tu->symbols.size() == 1U);
    auto hash = cursor_tu->symbols.front();

    // From a file that defines the macro itself, its own definition wins.
    auto own_sites = feature::definition_sites(query(), hash, a_h_id);
    ZASSERT(own_sites.size() == 1U);
    ZEXPECT(own_sites.front().path.ends_with("a.h"));

    // From a consumer that does not define it, every matching definition shows.
    auto all_sites = feature::definition_sites(query(), hash, a_cpp_id);
    ZEXPECT(all_sites.size() == 2U);

    // Across two projects sharing a header with the same macro definition, a
    // file defining the macro itself (unknown to the peer project) still
    // resolves to its own definition alone — from both a use and the #define.
    Tester own_tu;
    own_tu.add_file("a.h", R"(
        #define SHARED 1
    )");
    own_tu.add_focus("own.cpp", R"(
        #include "a.h"
        #undef SHARED
        #define §(own_def)SHARED 1
        int run_own() { return §(own_use)SHARED; }
    )");
    index_workspace(own_tu);
    auto own_id = focus_id;

    index::ProjectIndex peer_index(project.file_table);
    Tester peer_tu;
    peer_tu.add_file("a.h", R"(
        #define SHARED 1
    )");
    peer_tu.add_focus("peer.cpp", R"(
        #include "a.h"
        #undef SHARED
        #define SHARED 1
        int run_peer() { return SHARED; }
    )");
    peer_tu.kind = CompilationKind::Whole;
    ZASSERT(peer_tu.compile());
    auto peer_bytes = index::build_tu_index(*peer_tu.unit);
    ZASSERT(peer_index.merge(as_chars(peer_bytes), {}).has_value());

    auto multi = query().asking({
        index::IndexQuery{peer_index, project.file_table, nullptr}
    });
    for(auto offset: {own_tu.point("own_use"), own_tu.point("own_def")}) {
        auto cursor = multi.symbol_at(own_id, offset);
        ZASSERT(cursor);
        auto multi_sites = feature::definition(multi, *cursor);
        ZASSERT(multi_sites.size() == 1U);
        ZEXPECT(multi_sites.front().path.ends_with("own.cpp"));
    }
}

ZEST_CASE(UnservedDefinitionCandidates) {
    add_file("header.h", R"(
        int target_fn();
    )");
    add_file("other.h", R"(
        int unrelated_fn();
    )");
    add_focus("main.cpp", R"(
        #include "header.h"
        #include "other.h"
        int run() { return §(use)target_fn(); }
    )");
    index_workspace();
    auto other_id = project.file_table.intern(Spelling::absolute(TestVFS::path("other.h")));

    // Open both headers with diverged (uncompiled) buffers: only header.h is a
    // candidate for target_fn, never the unrelated dirty header other.h.
    fx.open(project.file_table.resolve(header_id), "// diverged\nint target_fn();\n", 1);
    fx.open(project.file_table.resolve(other_id), "// dirty\nint unrelated_fn();\n", 1);

    auto cursor = query().symbol_at(focus_id, point("use"));
    ZASSERT(cursor);
    auto candidates = query().unserved_definition_files(*cursor);
    ZASSERT(candidates.size() == 1U);
    ZEXPECT(candidates.front() == header_id);
}

};  // ZEST_SUITE(IndexQuery)

}  // namespace
}  // namespace clice::testing
