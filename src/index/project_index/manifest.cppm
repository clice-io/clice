module clice:index.project_index.manifest;

import :index.symbol;
import :support.prelude;
import :vfs.file_table;

namespace clice::index {

/// A place a document names another file, as a unit resolved it (a
/// LinkEdge): its 1-based line, the byte column its argument is searched
/// from, and the target's absolute path.
struct ResolvedLink {
    std::uint32_t line = 0;

    std::uint32_t column = 0;

    std::string target;
};

/// The instantiation resolutions a TU uses in one file — the ones it walked
/// and the ones the known keys it skipped there stand for — by the identity
/// of their set (index::use_hash), which the file's instantiation blob
/// stores.
struct InstantiationUse {
    VersionID file;
    std::uint64_t use = 0;

    friend bool operator==(const InstantiationUse&, const InstantiationUse&) = default;
};

/// What one TU's indexing produced, replaced wholesale by its next reindex:
/// the include tree over file versions (the TU index's nodes with their
/// path ids remapped, which with `absent` and `imports` is the TU's
/// dependency set for staleness) and the variant each file received, keyed by content-identity
/// so a re-merge can tell "already stored" from "new variant" without
/// touching any shard. In memory its versions are the file table's ids;
/// persisted, indexes into the version record ids it lists (serialize_manifest).
struct TUManifest {
    /// Milliseconds since epoch, sampled before the indexed build started.
    std::uint64_t built_at = 0;

    /// The peak of the own memory of the worker that indexed the TU, in
    /// bytes; zero when unmeasured. Its next run is admitted by it (see
    /// WorkerScheduler).
    std::uint64_t peak = 0;

    /// The identity of the command the TU was indexed under
    /// (command_identity), 0 when none was given.
    std::uint64_t command = 0;

    /// The TU's own file version.
    VersionID tu_version;

    std::vector<IncludeNode> nodes;

    /// FileVersion -> variant hash for every file this TU contributed a variant to,
    /// the TU's own file included. Deduplicated: one entry per file version
    /// even when the file was entered several times.
    std::vector<std::pair<VersionID, std::uint64_t>> contributions;

    /// A line naming a file the TU does not enter — a `__has_include`, an
    /// `#embed`, a `__has_embed` — in the file holding it: the document
    /// links computed from the index. Its target is a version without
    /// bytes: the link names a path, never a content.
    struct Link {
        VersionID file;

        std::uint32_t line = 0;

        std::uint32_t column = 0;

        VersionID target;

        friend bool operator==(const Link&, const Link&) = default;
    };

    std::vector<Link> links;

    /// The places the TU's failed lookups looked that held no file, as
    /// versions without bytes (content hash 0): a file appearing at one
    /// changes what the TU compiles to.
    std::vector<VersionID> absent;

    /// The versions the modules the TU imports were built from, their own
    /// imports' included, and the precompiled header it loads: the parse
    /// read those without entering their files, which carry no variant of
    /// the TU.
    std::vector<VersionID> imports;

    /// One entry per file holding instantiation resolutions the TU uses: what
    /// keeps those resolutions alive.
    std::vector<InstantiationUse> instantiations;

    /// A physical symlink/alias path traversed while indexing this unit,
    /// paired with the canonical file it resolved to.
    struct Alias {
        SpellingID spelling;

        Fid target;

        friend auto operator<=>(const Alias&, const Alias&) = default;
    };

    std::vector<Alias> aliases;

    friend bool operator==(const TUManifest&, const TUManifest&) = default;
};

/// Visit the raw id of every version a manifest names — its TU's, its
/// include tree's, its links', its contributions', its failed lookups', its
/// imports' and its instantiation uses' — by reference, const as
/// `manifest` is.
template <typename Manifest, typename Visit>
    requires std::same_as<std::remove_const_t<Manifest>, TUManifest>
void for_each_version(Manifest& manifest, Visit&& visit) {
    visit(manifest.tu_version.raw);
    for(auto& node: manifest.nodes) {
        visit(node.file);
    }
    for(auto& link: manifest.links) {
        visit(link.file.raw);
        visit(link.target.raw);
    }
    for(auto& version: views::keys(manifest.contributions)) {
        visit(version.raw);
    }
    for(auto& version: manifest.absent) {
        visit(version.raw);
    }
    for(auto& version: manifest.imports) {
        visit(version.raw);
    }
    for(auto& use: manifest.instantiations) {
        visit(use.file.raw);
    }
}

/// Serialize a manifest whose versions index `versions`, ascending version
/// record ids (varint-packed nodes inside a small reflected wrapper). Its
/// failed lookups and imports are kept as sets: they come back ascending.
/// `spelled_paths` holds portable strings indexed 1-based by
/// `IncludeNode::spelled`; `aliases` holds portable `(alias, target)` pairs.
std::vector<std::byte>
    serialize_manifest(const TUManifest& manifest,
                       llvm::ArrayRef<std::uint32_t> versions,
                       llvm::ArrayRef<std::string> spelled_paths = {},
                       llvm::ArrayRef<std::pair<std::string, std::string>> aliases = {});

/// A manifest as deserialized: its versions index `versions`, its nodes'
/// `spelled` fields index `spelled_paths` (1-based), and its physical aliases
/// arrive as portable `(alias, target)` pairs.
struct PersistedManifest {
    TUManifest manifest;

    std::vector<std::uint32_t> versions;

    std::vector<std::string> spelled_paths;

    std::vector<std::pair<std::string, std::string>> aliases;
};

/// Verify and decode a manifest blob; nullopt for corrupt, truncated or
/// old-format data, or a version index past the version table.
std::optional<PersistedManifest> deserialize_manifest(llvm::StringRef data);

}  // namespace clice::index
