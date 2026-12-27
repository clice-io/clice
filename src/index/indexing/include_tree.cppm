module clice:index.indexing.include_tree;

import :compile.compilation;
import :index.symbol;
import :support.prelude;

namespace clice::index {

/// The include tree of one compilation as the TU index carries it. Path
/// ids are TU-local; the focus file is always the last path, a convention
/// serialization and the indexer rely on.
struct IncludeTree {
    /// If a header file doesn't have a #pragma once or guard macro, each
    /// inclusion of it introduces a new node; the path is stored once.
    std::vector<std::string> paths;

    /// Parallel to `paths`: hash of the bytes this compilation actually
    /// consumed per file (0 = the buffer was unavailable for hashing).
    /// Freshness baselines built from these describe what the index was
    /// built from, never a later disk state.
    std::vector<std::uint64_t> content_hashes;

    /// Sparse non-canonical compiler spellings referenced by
    /// `IncludeNode::spelled` (1-based); empty when every file was reached
    /// canonically.
    std::vector<std::string> spelled_paths;

    /// Every include edge of the parse. Besides backing `path_id` lookups,
    /// these are the TU's include dependencies for shard freshness checks,
    /// so it keeps every edge even when no index entry ends up in the
    /// included file.
    std::vector<IncludeNode> nodes;

    /// A line naming a file the parse does not enter — a `__has_include`,
    /// an `#embed`, a `__has_embed` — by the path id of the file holding it,
    /// its 1-based line, the byte column of the directive's token and the
    /// target's absolute path (TUManifest::Link).
    struct Link {
        std::uint32_t file = 0;

        std::uint32_t line = 0;

        std::uint32_t column = 0;

        std::string target;
    };

    std::vector<Link> links;

    /// Build-time only: each FileID (one header context) to the node that
    /// entered it, no_node for a file entered without an include directive.
    /// FileIDs mean nothing outside the compilation.
    llvm::DenseMap<clang::FileID, std::uint32_t> file_nodes;

    /// Build the tree for `unit`. The nodes cover the union of every file
    /// included in this parse (from the replayed directives) and
    /// `indexed_fids` — the files the index actually recorded entries for.
    /// The latter can lie outside the directives universe: with a preamble
    /// PCH the preamble headers' FileIDs are loaded from the AST file and
    /// this parse's preprocessor callbacks never see them. Their include
    /// chains are recovered through the SourceManager, which preserves
    /// include locations across PCH boundaries.
    static IncludeTree from(CompilationUnit& unit, llvm::ArrayRef<clang::FileID> indexed_fids = {});

    /// The node that entered `fid`, or no_node for a file entered without an
    /// include directive (the focus file, synthetic buffers) — and,
    /// defensively, for a fid missing from the table: the indexer must
    /// never crash on unexpected input.
    std::uint32_t node_of(clang::FileID fid) const;

    /// The path of the file `fid` refers to. A fid without a node resolves
    /// to the focus file's path: nothing of the synthetic buffers
    /// (<built-in>, <command line>) is indexed.
    std::uint32_t path_id(clang::FileID fid) const {
        auto node = node_of(fid);
        if(node != no_node) {
            return nodes[node].file;
        }
        return paths.size() - 1;
    }
};

}  // namespace clice::index
