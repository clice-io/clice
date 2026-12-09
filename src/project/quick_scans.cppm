module clice:project.quick_scans;

import :index.database;
import :support.prelude;
import :syntax.scan;
import :vfs.file_system;
import :vfs.ids;

namespace clice {

class Project;

constexpr inline std::uint32_t quick_scan_format_version = 1;

struct QuickScanRecord {
    vfs::Stamp stamp;
    std::uint64_t content_hash = 0;
    std::shared_ptr<const ScanResult> scan;
};

std::vector<std::byte> encode_quick_scan_header();
std::vector<std::byte> encode_quick_scan(const QuickScanRecord& record);
bool valid_quick_scan_header(llvm::StringRef bytes);
std::optional<QuickScanRecord> decode_quick_scan(llvm::StringRef bytes);

/// The reliable quick scans the project database carries between sessions.
/// Paths are persisted, never Fids; a restored pair only lets a live stat
/// prove the bytes unchanged, it is not a fresh disk observation.
class SavedQuickScans {
public:
    /// Merge the database's records. Newer in-memory records win.
    void load(Project& project);

    /// Record a reliable raw scan.
    void record(Project& project,
                Fid fid,
                const DiskObservation& observation,
                std::shared_ptr<const ScanResult> scan);

    /// Drop records for files no longer in the dependency graph.
    void retain(Project& project, llvm::ArrayRef<Fid> files);

    void begin_save(Project& project,
                    std::vector<index::BlobDatabase::Blob>& blobs,
                    llvm::SmallVectorImpl<index::BlobKey>& removals);
    void abandon_save();
    void commit_save();

    /// A replacement database starts with no persisted state: save every
    /// current record into it instead of loading the discarded one again.
    void forget_persisted();

    bool has_unsaved_state(const Project& project) const;
    const QuickScanRecord* find(Fid fid) const;
    std::size_t size() const {
        return current.size();
    }

private:
    bool writable(const Project& project) const;
    std::string key(Project& project, Fid fid) const;

    llvm::DenseMap<Fid, QuickScanRecord> current;
    llvm::DenseMap<Fid, QuickScanRecord> changed;
    llvm::DenseMap<Fid, QuickScanRecord> written;
    llvm::StringSet<> removals;
    llvm::StringSet<> written_removals;

    bool header_changed = true;
    bool header_written = false;
};

}  // namespace clice
