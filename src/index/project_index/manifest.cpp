module clice;

import :index.columns;
import :index.format;
import :index.project_index.layout;
import :index.project_index.manifest;

namespace clice::index {

namespace {

std::vector<std::uint8_t> version_set(llvm::ArrayRef<VersionID> versions,
                                      std::uint32_t version_count) {
    Bitmap set;
    for(auto version: versions) {
        set.add(version.raw);
    }
    return write_postings(set, version_count);
}

template <typename Seq>
std::optional<std::vector<VersionID>> version_set_of(const Seq& bytes,
                                                     std::uint32_t version_count) {
    auto set =
        read_postings(llvm::ArrayRef<std::uint8_t>(bytes.data(), bytes.size()), version_count);
    if(!set) {
        return std::nullopt;
    }
    std::vector<VersionID> versions;
    for(std::uint32_t version: *set) {
        versions.push_back(VersionID{version});
    }
    return versions;
}

}  // namespace

std::vector<std::byte>
    serialize_manifest(const TUManifest& manifest,
                       llvm::ArrayRef<std::uint32_t> versions,
                       llvm::ArrayRef<std::string> spelled_paths,
                       llvm::ArrayRef<std::pair<std::string, std::string>> aliases) {
    TUManifestBlob blob;
    blob.format_version = index_format_version;
    blob.built_at = manifest.built_at;
    blob.peak = manifest.peak;
    blob.command = manifest.command;
    Bitmap ids;
    ids.addMany(versions.size(), versions.data());
    blob.version_bound = versions.empty() ? 0 : versions.back() + 1;
    blob.versions = write_postings(ids, blob.version_bound);
    blob.tu_version = manifest.tu_version.raw;

    blob.node_count = static_cast<std::uint32_t>(manifest.nodes.size());
    blob.nodes.reserve(manifest.nodes.size() * 5);
    const IncludeNode* previous = nullptr;
    for(auto& node: manifest.nodes) {
        write_varint(blob.nodes, node.file);
        bool sibling = previous && previous->parent == node.parent;
        write_varint(blob.nodes, sibling ? 0 : node.parent == no_node ? 1 : node.parent + 2);
        bool delta = sibling && node.line >= previous->line;
        auto line = delta ? node.line - previous->line : node.line;
        bool braces = node.macro_braces != 0;
        bool spelled = node.spelled != 0;
        write_varint(blob.nodes,
                     (std::uint64_t(line) << 4) | (spelled ? 8 : 0) | (braces ? 4 : 0) |
                         (node.skipped ? 2 : 0) | (delta ? 1 : 0));
        // Zigzag: a macro that closes more than it opens counts down.
        if(braces) {
            auto value = std::int64_t(node.macro_braces);
            write_varint(blob.nodes, (std::uint64_t(value) << 1) ^ std::uint64_t(value >> 63));
        }
        if(spelled) {
            write_varint(blob.nodes, node.spelled - 1);
        }
        previous = &node;
    }

    blob.contribution_count = static_cast<std::uint32_t>(manifest.contributions.size());
    blob.contributions.reserve(manifest.contributions.size() * 10);
    for(auto& [version, hash]: manifest.contributions) {
        write_varint(blob.contributions, version.raw);
        std::uint8_t bytes[8];
        std::memcpy(bytes, &hash, sizeof(hash));
        blob.contributions.insert(blob.contributions.end(), bytes, bytes + sizeof(bytes));
    }

    for(auto& link: manifest.links) {
        blob.link_files.push_back(link.file.raw);
        blob.link_lines.push_back(link.line);
        blob.link_columns.push_back(link.column);
        blob.link_targets.push_back(link.target.raw);
    }

    auto version_count = static_cast<std::uint32_t>(versions.size());
    blob.absent = version_set(manifest.absent, version_count);
    blob.imports = version_set(manifest.imports, version_count);

    for(auto& use: manifest.instantiations) {
        blob.instantiation_files.push_back(use.file.raw);
        blob.instantiation_uses.push_back(use.use);
    }

    blob.spelled_paths.assign(spelled_paths.begin(), spelled_paths.end());
    for(auto& [alias, target]: aliases) {
        blob.alias_paths.push_back(alias);
        blob.alias_targets.push_back(target);
    }

    return encode(blob);
}

std::optional<PersistedManifest> deserialize_manifest(llvm::StringRef data) {
    auto verified = verify_root<TUManifestBlob>(data, "TU manifest");
    if(!verified) {
        return std::nullopt;
    }
    auto& root = *verified;

    // The counts size reserves below and are untrusted; a node occupies at
    // least 3 payload bytes (three varints) and a contribution at least 9
    // (varint + 8-byte hash), so a count beyond these bounds cannot be
    // honest and must not reach an allocator.
    if(root.node_count > root.nodes.size() / 3 ||
       root.contribution_count > root.contributions.size() / 9) {
        return std::nullopt;
    }

    auto ids =
        read_postings(llvm::ArrayRef<std::uint8_t>(root.versions.data(), root.versions.size()),
                      root.version_bound);
    // The bound is one past the last id: no other bound writes these bytes.
    if(!ids ||
       (ids->isEmpty() ? root.version_bound != 0 : ids->maximum() + 1 != root.version_bound)) {
        return std::nullopt;
    }
    PersistedManifest persisted;
    persisted.versions.assign(ids->begin(), ids->end());
    auto version_count = static_cast<std::uint32_t>(persisted.versions.size());
    auto& manifest = persisted.manifest;
    manifest.built_at = root.built_at;
    manifest.peak = root.peak;
    manifest.command = root.command;
    manifest.tu_version = VersionID{root.tu_version};

    constexpr std::uint64_t id_max = std::numeric_limits<std::uint32_t>::max();
    llvm::ArrayRef<std::uint8_t> nodes(root.nodes);
    std::uint32_t pos = 0;
    manifest.nodes.reserve(root.node_count);
    auto spelled_count = root.spelled_paths.size();
    for(std::uint32_t i = 0; i < root.node_count; i += 1) {
        auto read_version = read_varint(nodes, pos);
        auto read_parent = read_version ? read_varint(nodes, pos) : std::nullopt;
        auto read_code = read_parent ? read_varint(nodes, pos) : std::nullopt;
        if(!read_code) {
            return std::nullopt;
        }
        auto version = *read_version;
        auto parent = *read_parent;
        auto code = *read_code;
        // Parents may follow their children (the include tree resolves
        // parent chains after appending the child), so only bounds are
        // checked; consumers walking parents must carry their own visited
        // set.
        auto* previous = manifest.nodes.empty() ? nullptr : &manifest.nodes.back();
        bool delta = (code & 1) != 0;
        if(version > id_max || parent > std::uint64_t(root.node_count) + 1 ||
           (parent == 0 && !previous) || (delta && parent != 0)) {
            return std::nullopt;
        }
        auto line = (code >> 4) + (delta ? previous->line : 0);
        if(line > id_max) {
            return std::nullopt;
        }
        std::int64_t braces = 0;
        if((code & 4) != 0) {
            auto zigzag = read_varint(nodes, pos);
            if(!zigzag) {
                return std::nullopt;
            }
            braces = std::int64_t(*zigzag >> 1) ^ -std::int64_t(*zigzag & 1);
            if(braces == 0 || braces < std::numeric_limits<std::int32_t>::min() ||
               braces > std::numeric_limits<std::int32_t>::max()) {
                return std::nullopt;
            }
        }
        std::uint32_t spelled = 0;
        if((code & 8) != 0) {
            auto idx = read_varint(nodes, pos);
            if(!idx || *idx >= spelled_count) {
                return std::nullopt;
            }
            spelled = static_cast<std::uint32_t>(*idx) + 1;
        }
        manifest.nodes.push_back({
            .file = static_cast<std::uint32_t>(version),
            .parent = parent == 0   ? previous->parent
                      : parent == 1 ? no_node
                                    : static_cast<std::uint32_t>(parent - 2),
            .line = static_cast<std::uint32_t>(line),
            .skipped = (code & 2) != 0,
            .macro_braces = static_cast<std::int32_t>(braces),
            .spelled = spelled,
        });
    }
    if(pos != nodes.size()) {
        return std::nullopt;
    }

    llvm::ArrayRef<std::uint8_t> contributions(root.contributions);
    pos = 0;
    manifest.contributions.reserve(root.contribution_count);
    for(std::uint32_t i = 0; i < root.contribution_count; i += 1) {
        auto version = read_varint(contributions, pos);
        if(!version || *version > id_max) {
            return std::nullopt;
        }
        if(pos + 8 > contributions.size()) {
            return std::nullopt;
        }
        std::uint64_t hash = 0;
        std::memcpy(&hash, contributions.data() + pos, sizeof(hash));
        pos += 8;
        manifest.contributions.emplace_back(VersionID{static_cast<std::uint32_t>(*version)}, hash);
    }
    if(pos != contributions.size()) {
        return std::nullopt;
    }

    auto links = root.link_files.size();
    if(root.link_lines.size() != links || root.link_columns.size() != links ||
       root.link_targets.size() != links) {
        return std::nullopt;
    }
    for(std::uint32_t i = 0; i < links; i += 1) {
        manifest.links.push_back({
            .file = VersionID{root.link_files[i]},
            .line = root.link_lines[i],
            .column = root.link_columns[i],
            .target = VersionID{root.link_targets[i]},
        });
    }

    auto absent = version_set_of(root.absent, version_count);
    auto imports = version_set_of(root.imports, version_count);
    if(!absent || !imports) {
        return std::nullopt;
    }
    manifest.absent = std::move(*absent);
    manifest.imports = std::move(*imports);

    if(root.instantiation_uses.size() != root.instantiation_files.size() ||
       ranges::any_of(root.instantiation_uses,
                      [](std::uint64_t use) { return reserved_key(use); })) {
        return std::nullopt;
    }
    for(std::uint32_t i = 0; i < root.instantiation_files.size(); i += 1) {
        manifest.instantiations.push_back({
            .file = VersionID{root.instantiation_files[i]},
            .use = root.instantiation_uses[i],
        });
    }

    if(root.alias_paths.size() != root.alias_targets.size()) {
        return std::nullopt;
    }
    persisted.spelled_paths.reserve(root.spelled_paths.size());
    for(auto& path: root.spelled_paths) {
        persisted.spelled_paths.emplace_back(llvm::StringRef(path).str());
    }
    persisted.aliases.reserve(root.alias_paths.size());
    for(std::uint32_t i = 0; i < root.alias_paths.size(); i += 1) {
        persisted.aliases.emplace_back(llvm::StringRef(root.alias_paths[i]).str(),
                                       llvm::StringRef(root.alias_targets[i]).str());
    }

    bool in_table = true;
    for_each_version(manifest, [&](std::uint32_t version) {
        in_table = in_table && version < version_count;
    });
    if(!in_table) {
        return std::nullopt;
    }
    return persisted;
}

}  // namespace clice::index
