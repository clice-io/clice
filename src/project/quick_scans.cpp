module clice;

import :index.format;
import :index.project_index;
import :project.project;
import :project.quick_scans;
import :support.logging;
import :support.prelude;
import :support.version;
import :vfs.path;

namespace clice {

namespace {

template <template <typename> typename Seq>
struct QuickScanHeaderBlobOf {
    std::uint32_t format_version = 0;
    Seq<char> scanner_version;
};

using QuickScanHeaderBlob = QuickScanHeaderBlobOf<codec::blob::Owned>;

template <template <typename> typename Seq>
struct QuickScanIncludeBlobOf {
    Seq<char> path;
    std::uint32_t offset = 0;
    std::uint32_t name_offset = 0;
    std::uint32_t name_length = 0;
    bool conditional = false;
    std::uint16_t conditional_depth = 0;
    bool is_angled = false;
    bool is_include_next = false;
};

template <template <typename> typename Seq>
struct QuickScanBlobOf {
    std::uint64_t size = 0;
    std::int64_t mtime_ns = 0;
    std::int64_t ctime_ns = 0;
    std::uint64_t device = 0;
    std::uint64_t file = 0;
    std::uint64_t file_high = 0;
    std::uint64_t content_hash = 0;
    Seq<char> module_name;
    bool is_interface_unit = false;
    bool in_global_fragment = false;
    bool need_preprocess = false;
    bool utf8 = false;
    bool has_import = false;
    std::uint64_t directives_hash = 0;
    Seq<QuickScanIncludeBlobOf<Seq>> includes;
};

using QuickScanBlob = QuickScanBlobOf<codec::blob::Owned>;

std::string string_of(const auto& bytes) {
    return std::string(bytes.data(), bytes.size());
}

std::string scanner_identity() {
    return std::format("{}|{}|{}", version, commit, clang::getClangFullVersion());
}

}  // namespace

std::vector<std::byte> encode_quick_scan_header() {
    QuickScanHeaderBlob blob;
    blob.format_version = quick_scan_format_version;
    blob.scanner_version = scanner_identity();
    return index::encode(blob);
}

bool valid_quick_scan_header(llvm::StringRef bytes) {
    auto root = codec::blob::view<QuickScanHeaderBlob>(as_bytes(bytes));
    if(!root || (*root)->format_version != quick_scan_format_version) {
        return false;
    }
    return string_of((*root)->scanner_version) == scanner_identity();
}

std::vector<std::byte> encode_quick_scan(const QuickScanRecord& record) {
    auto& scan = *record.scan;
    QuickScanBlob blob;
    blob.size = record.stamp.size;
    blob.mtime_ns = record.stamp.mtime_ns;
    blob.ctime_ns = record.stamp.ctime_ns;
    blob.device = record.stamp.id.device;
    blob.file = record.stamp.id.file;
    blob.file_high = record.stamp.id.file_high;
    blob.content_hash = record.content_hash;
    blob.module_name = scan.module_name;
    blob.is_interface_unit = scan.is_interface_unit;
    blob.in_global_fragment = scan.in_global_fragment;
    blob.need_preprocess = scan.need_preprocess;
    blob.utf8 = scan.utf8;
    blob.has_import = scan.has_import;
    blob.directives_hash = scan.directives_hash;
    for(auto& include: scan.includes) {
        blob.includes.push_back({
            .path = include.path,
            .offset = include.offset,
            .name_offset = include.name_offset,
            .name_length = include.name_length,
            .conditional = include.conditional,
            .conditional_depth = include.conditional_depth,
            .is_angled = include.is_angled,
            .is_include_next = include.is_include_next,
        });
    }
    return index::encode(blob);
}

std::optional<QuickScanRecord> decode_quick_scan(llvm::StringRef bytes) {
    auto root = codec::blob::view<QuickScanBlob>(as_bytes(bytes));
    if(!root) {
        return std::nullopt;
    }
    auto& value = **root;
    auto scan = std::make_shared<ScanResult>();
    scan->module_name = string_of(value.module_name);
    scan->is_interface_unit = value.is_interface_unit;
    scan->in_global_fragment = value.in_global_fragment;
    scan->need_preprocess = value.need_preprocess;
    scan->utf8 = value.utf8;
    scan->has_import = value.has_import;
    scan->directives_hash = value.directives_hash;
    for(auto& include: value.includes) {
        scan->includes.push_back({
            .path = string_of(include.path),
            .offset = include.offset,
            .name_offset = include.name_offset,
            .name_length = include.name_length,
            .conditional = include.conditional,
            .conditional_depth = include.conditional_depth,
            .is_angled = include.is_angled,
            .is_include_next = include.is_include_next,
        });
    }
    return QuickScanRecord{
        .stamp =
            {
                    .size = value.size,
                    .mtime_ns = value.mtime_ns,
                    .ctime_ns = value.ctime_ns,
                    .id =
                    {
                        .device = value.device,
                        .file = value.file,
                        .file_high = value.file_high,
                    }, },
        .content_hash = value.content_hash,
        .scan = std::move(scan),
    };
}

void SavedQuickScans::load(Project& project) {
    auto* db = project.database.get();
    if(!db) {
        return;
    }

    Timer timer;
    std::size_t restored = 0;
    std::size_t invalid = 0;
    auto header = db->read(index::BlobKind::QuickScanHeader, "header");
    if(!header || !valid_quick_scan_header(header.buffer->getBuffer())) {
        invalid = header ? 1 : 0;
        if(!db->read_only()) {
            db->for_each_key(index::BlobKind::QuickScan,
                             [&](llvm::StringRef key) { removals.insert(key.str()); });
            header_changed = true;
        }
        LOG_PERF("startup",
                 "phase=quick_scan_load records=0 invalid={} elapsed_ms={}",
                 invalid,
                 timer.ms());
        return;
    }
    header_changed = false;

    db->for_each(index::BlobKind::QuickScan, [&](llvm::StringRef key, index::ReadBlob blob) {
        auto decoded = decode_quick_scan(blob.buffer->getBuffer());
        if(!decoded) {
            invalid += 1;
            if(!db->read_only()) {
                removals.insert(key.str());
            }
            return true;
        }
        auto fid = project.file_table.intern(project.index.local(key));
        if(current.contains(fid)) {
            return true;
        }
        auto hash = decoded->content_hash;
        auto it = current.try_emplace(fid, std::move(*decoded)).first;
        project.dep_graph.quick_scans.results.try_emplace({fid, hash}, it->second.scan);
        project.file_table.disk.restore_pair(fid, it->second.stamp, hash);
        restored += 1;
        return true;
    });
    LOG_PERF("startup",
             "phase=quick_scan_load records={} invalid={} elapsed_ms={}",
             restored,
             invalid,
             timer.ms());
}

std::string SavedQuickScans::key(Project& project, Fid fid) const {
    return project.index.portable(project.file_table.resolve(fid));
}

void SavedQuickScans::record(Project& project,
                             Fid fid,
                             const DiskObservation& observation,
                             std::shared_ptr<const ScanResult> scan) {
    assert(observation.reliable);
    QuickScanRecord record{
        .stamp = observation.stamp,
        .content_hash = observation.hash,
        .scan = std::move(scan),
    };
    current[fid] = record;
    if(project.database && project.database->read_only()) {
        return;
    }
    changed[fid] = std::move(record);
    if(!removals.empty()) {
        removals.erase(key(project, fid));
    }
}

void SavedQuickScans::retain(Project& project, llvm::ArrayRef<Fid> files) {
    llvm::DenseSet<Fid> live;
    live.insert_range(files);
    llvm::SmallVector<Fid> dropped;
    for(auto& [fid, record]: current) {
        if(!live.contains(fid)) {
            dropped.push_back(fid);
        }
    }
    for(auto fid: dropped) {
        if(writable(project)) {
            removals.insert(key(project, fid));
        }
        changed.erase(fid);
        current.erase(fid);
    }
}

void SavedQuickScans::begin_save(Project& project,
                                 std::vector<index::BlobDatabase::Blob>& blobs,
                                 llvm::SmallVectorImpl<index::BlobKey>& batch_removals) {
    if(!writable(project)) {
        return;
    }
    if(header_changed) {
        blobs.push_back({index::BlobKind::QuickScanHeader, "header", encode_quick_scan_header()});
        header_changed = false;
        header_written = true;
    }

    for(auto& [fid, record]: changed) {
        auto path = key(project, fid);
        blobs.push_back({index::BlobKind::QuickScan, path, encode_quick_scan(record)});
        removals.erase(path);
        written[fid] = std::move(record);
    }
    changed.clear();

    for(auto& path: removals) {
        batch_removals.push_back({index::BlobKind::QuickScan, path.getKey().str()});
        written_removals.insert(path.getKey());
    }
    removals.clear();
}

void SavedQuickScans::abandon_save() {
    header_changed = header_changed || header_written;
    header_written = false;
    for(auto& [fid, record]: written) {
        if(current.contains(fid)) {
            changed.try_emplace(fid, std::move(record));
        }
    }
    written.clear();
    for(auto& path: written_removals) {
        removals.insert(path.getKey());
    }
    written_removals.clear();
}

void SavedQuickScans::commit_save() {
    written.clear();
    written_removals.clear();
    header_written = false;
}

void SavedQuickScans::forget_persisted() {
    changed = current;
    written.clear();
    removals.clear();
    written_removals.clear();
    header_changed = true;
    header_written = false;
}

bool SavedQuickScans::writable(const Project& project) const {
    return project.database && !project.database->read_only();
}

bool SavedQuickScans::has_unsaved_state(const Project& project) const {
    return writable(project) &&
           (header_changed || header_written || !changed.empty() || !written.empty() ||
            !removals.empty() || !written_removals.empty());
}

const QuickScanRecord* SavedQuickScans::find(Fid fid) const {
    auto it = current.find(fid);
    return it == current.end() ? nullptr : &it->second;
}

}  // namespace clice
