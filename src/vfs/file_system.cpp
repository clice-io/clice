module clice;

import :support.logging;
import :vfs.file_system;
import :vfs.path;

namespace clice::vfs {

namespace {

/// Serves a buffer the process keeps to one compile.
class SharedBuffer : public llvm::MemoryBuffer {
public:
    SharedBuffer(std::shared_ptr<const llvm::MemoryBuffer> owner, bool requires_terminator) :
        owner(std::move(owner)) {
        init(this->owner->getBufferStart(), this->owner->getBufferEnd(), requires_terminator);
    }

    llvm::StringRef getBufferIdentifier() const override {
        return owner->getBufferIdentifier();
    }

    BufferKind getBufferKind() const override {
        return owner->getBufferKind();
    }

private:
    std::shared_ptr<const llvm::MemoryBuffer> owner;
};

#ifdef _WIN32

/// A directory asked about this often within one operation is listed.
constexpr unsigned list_after = 8;

/// A directory with more entries is not kept: the few names asked about
/// it would not pay for all of them.
constexpr std::size_t list_limit = 4096;

/// The statuses of a directory's entries, links left out; empty when it
/// is remote, cannot be listed or holds too many.
llvm::StringMap<fs::Status> list_statuses(llvm::StringRef dir) {
    llvm::StringMap<fs::Status> entries;
    auto listed = fs::Directory::open(dir);
    if(!listed) {
        return entries;
    }
    if(auto volume = listed->volume(); !volume || volume->remote) {
        return entries;
    }
    std::size_t count = 0;
    for(auto& entry: *listed | views::take(list_limit + 1)) {
        count += 1;
        if(!entry || count > list_limit) {
            entries.clear();
            return entries;
        }
        if(auto status = entry->status(); status && status->type != fs::FileType::Symlink) {
            entries.try_emplace(entry->name, *status);
        }
    }
    return entries;
}

#endif

/// Source files kept across the compiles of a process, by the path they
/// were opened under: every compile reads each header it includes, and
/// most are the bytes the compile before read. A file is served again
/// while a status of it matches the one it was read under — size, mtime
/// and ID, the evidence the master's own change checks rest on — and only
/// a file read in one piece whose mtime lay outside the guard window is
/// kept at all.
class SourceCache {
public:
    struct Entry {
        fs::Status status;
        std::string real_name;
        std::shared_ptr<const llvm::MemoryBuffer> content;
        std::uint64_t used = 0;
    };

    std::optional<Entry> find(llvm::StringRef path, const fs::Status& status) {
        std::lock_guard lock(mutex);
        auto it = entries.find(path);
        if(it == entries.end() || Stamp::of(it->second.status) != Stamp::of(status)) {
            return std::nullopt;
        }
        clock += 1;
        it->second.used = clock;
        return it->second;
    }

    void insert(llvm::StringRef path, Entry entry) {
        if(entry.content->getBufferSize() > budget) {
            return;
        }
        std::lock_guard lock(mutex);
        clock += 1;
        entry.used = clock;
        auto [it, inserted] = entries.try_emplace(path);
        if(!inserted) {
            bytes -= cost(*it);
        }
        it->second = std::move(entry);
        bytes += cost(*it);
        while(bytes > budget) {
            auto oldest = ranges::min_element(entries, {}, [](const auto& candidate) {
                return candidate.second.used;
            });
            bytes -= cost(*oldest);
            entries.erase(oldest);
        }
    }

private:
    constexpr static std::size_t budget = 128 << 20;

    /// An entry's memory, its bookkeeping included: a cache of empty
    /// headers is not free.
    static std::size_t cost(const llvm::StringMapEntry<Entry>& entry) {
        return entry.getKeyLength() + entry.second.real_name.size() +
               entry.second.content->getBufferSize() + 256;
    }

    std::mutex mutex;
    llvm::StringMap<Entry> entries;
    std::size_t bytes = 0;
    std::uint64_t clock = 0;
};

SourceCache& sources() {
    static SourceCache cache;
    return cache;
}

/// The mappings keep_mapped() made: one per file while anything holds it —
/// a compile's buffer, an open document, a stateless worker's last
/// requests. A mapping serves while the file stats as it did when mapped.
class Mappings {
public:
    std::shared_ptr<const llvm::MemoryBuffer> keep(llvm::StringRef path) {
        auto file = fs::File::open(path);
        if(!file) {
            return nullptr;
        }
        auto status = file->status();
        if(!status) {
            return nullptr;
        }
        auto key = spelling(path);
        std::lock_guard lock(mutex);
        auto mapping = held(key, *status);
        if(!mapping) {
            auto mapped = llvm::MemoryBuffer::getOpenFile(file->native_handle(),
                                                          path,
                                                          status->size,
                                                          /*RequiresNullTerminator=*/false,
                                                          /*IsVolatile=*/false);
            if(!mapped) {
                return nullptr;
            }
            mapping = std::move(*mapped);
            llvm::SmallVector<std::string> released;
            for(auto& entry: entries) {
                if(entry.second.buffer.expired()) {
                    released.push_back(entry.first().str());
                }
            }
            for(auto& path: released) {
                entries.erase(path);
            }
            entries[key] = {.status = *status, .buffer = mapping};
        }
        return mapping;
    }

    /// The mapping of `path` while one is held and the file stats as
    /// `status`; nullptr else.
    std::shared_ptr<const llvm::MemoryBuffer> find(llvm::StringRef path, const fs::Status& status) {
        auto key = spelling(path);
        std::lock_guard lock(mutex);
        return held(key, status);
    }

private:
    /// The master names a PCH as the store spells it, clang as the
    /// compile's arguments do (on Windows the two mix separators
    /// differently): compare them in one spelling.
    static std::string spelling(llvm::StringRef path) {
        std::string key = path.str();
        path::canonicalize(key);
        return key;
    }

    std::shared_ptr<const llvm::MemoryBuffer> held(llvm::StringRef key, const fs::Status& status) {
        auto it = entries.find(key);
        if(it == entries.end() || Stamp::of(it->second.status) != Stamp::of(status)) {
            return nullptr;
        }
        return it->second.buffer.lock();
    }

    struct Entry {
        fs::Status status;
        std::weak_ptr<const llvm::MemoryBuffer> buffer;
    };

private:
    std::mutex mutex;

    llvm::StringMap<Entry> entries;
};

Mappings& mapped() {
    static Mappings mappings;
    return mappings;
}

/// A source file served from the process's cache.
class CachedSource : public llvm::vfs::File {
public:
    CachedSource(std::string name, SourceCache::Entry entry) :
        name(std::move(name)), entry(std::move(entry)) {}

    llvm::ErrorOr<llvm::vfs::Status> status() override {
        return to_llvm(entry.status, name);
    }

    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>>
        getBuffer(const llvm::Twine&, int64_t, bool, bool) override {
        return std::make_unique<SharedBuffer>(entry.content, true);
    }

    llvm::ErrorOr<std::string> getName() override {
        return entry.real_name.empty() ? name : entry.real_name;
    }

    std::error_code close() override {
        return {};
    }

private:
    std::string name;
    SourceCache::Entry entry;
};

/// A file a compile opened, answering its status through the handle it
/// was opened by. A source file is read once, whole, its status reporting
/// the size read: a save rewriting it in place changes the size between a
/// status and a read, which clang's check of what it read would take for
/// an error. A binary file is read the way clang asks.
class DiskFile : public llvm::vfs::File {
public:
    /// `key` is the absolute path the process keeps the file's content or
    /// mapping under.
    DiskFile(fs::File file,
             std::string name,
             std::string real_name,
             std::string key,
             bool source,
             std::shared_ptr<llvm::StringMap<std::uint64_t>> watched_hashes = nullptr,
             std::string watched_key = {}) :
        file(std::move(file)), name(std::move(name)), real_name(std::move(real_name)),
        key(std::move(key)), source(source), watched_hashes(std::move(watched_hashes)),
        watched_key(std::move(watched_key)) {}

    llvm::ErrorOr<llvm::vfs::Status> status() override {
        auto status = file.status();
        if(!status) {
            return status.error();
        }
        auto result = to_llvm(*status, name);
        if(!source || status->type != fs::FileType::Regular) {
            return result;
        }
        if(auto error = load()) {
            return error;
        }
        return llvm::vfs::Status::copyWithNewSize(result, content->getBufferSize());
    }

    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> getBuffer(const llvm::Twine& buffer_name,
                                                                 int64_t size,
                                                                 bool requires_terminator,
                                                                 bool is_volatile) override {
        if(!source) {
            if(!requires_terminator && !is_volatile) {
                if(auto status = file.status()) {
                    if(auto kept = mapped().find(key, *status)) {
                        return std::make_unique<SharedBuffer>(std::move(kept), false);
                    }
                }
            }
            return llvm::MemoryBuffer::getOpenFile(file.native_handle(),
                                                   buffer_name,
                                                   size,
                                                   requires_terminator,
                                                   is_volatile);
        }
        if(auto error = load()) {
            return error;
        }
        return std::make_unique<SharedBuffer>(content, true);
    }

    llvm::ErrorOr<std::string> getName() override {
        return real_name.empty() ? name : real_name;
    }

    std::error_code close() override {
        return file.close();
    }

private:
    std::error_code load() {
        if(content) {
            return {};
        }
        auto before = file.status();
        auto loaded = llvm::MemoryBuffer::getOpenFile(file.native_handle(),
                                                      name,
                                                      /*FileSize=*/-1,
                                                      /*RequiresNullTerminator=*/true,
                                                      /*IsVolatile=*/true);
        if(!loaded) {
            return loaded.getError();
        }
        content = std::move(*loaded);
        if(watched_hashes) {
            if(auto it = watched_hashes->find(watched_key); it != watched_hashes->end()) {
                it->second = content_hash(content->getBuffer());
            }
        }
        auto after = file.status();
        if(before && after && after->type == fs::FileType::Regular &&
           Stamp::of(*before) == Stamp::of(*after) && stable_mtime(Stamp::of(*after).mtime_ns)) {
            sources().insert(key, {.status = *after, .real_name = real_name, .content = content});
        }
        return {};
    }

    fs::File file;
    std::string name;
    std::string real_name;
    std::string key;
    bool source;
    std::shared_ptr<llvm::StringMap<std::uint64_t>> watched_hashes;
    std::string watched_key;
    std::shared_ptr<const llvm::MemoryBuffer> content;
};

std::unexpected<FileError> failed(FileError::Operation operation,
                                  llvm::StringRef path,
                                  std::error_code code) {
    return std::unexpected(FileError{.operation = operation, .path = path.str(), .code = code});
}

}  // namespace

std::expected<std::string, FileError> read_bytes(llvm::StringRef path) {
    std::string bytes;
    if(auto error = fs::read_file(bytes, path)) {
        return failed(FileError::Operation::Read, path, error);
    }
    return bytes;
}

std::expected<std::string, FileError> read_text(llvm::StringRef path) {
    auto text = read_bytes(path);
    if(text) {
        text->erase(0, text->size() - without_bom(*text).size());
    }
    return text;
}

std::expected<std::vector<std::string>, FileError> list_names(llvm::StringRef directory) {
    auto entries = fs::Directory::open(directory);
    if(!entries) {
        return failed(FileError::Operation::List, directory, entries.error());
    }
    std::vector<std::string> names;
    for(auto& entry: *entries) {
        if(!entry) {
            return failed(FileError::Operation::List, directory, entry.error());
        }
        names.push_back(std::move(entry->name));
    }
    return names;
}

std::expected<void, FileError> write_file(llvm::StringRef path, llvm::StringRef content) {
    if(auto error = fs::write_file(path, content)) {
        return failed(FileError::Operation::Write, path, error);
    }
    return {};
}

std::expected<void, FileError> create_directories(llvm::StringRef path) {
    if(auto made = fs::create_directories(path); !made) {
        return failed(FileError::Operation::CreateDirectory, path, made.error());
    }
    return {};
}

std::expected<void, FileError> remove(llvm::StringRef path) {
    if(auto removed = fs::remove(path); !removed) {
        return failed(FileError::Operation::Remove, path, removed.error());
    }
    return {};
}

std::optional<bool> starts_with_bom(llvm::StringRef path) {
    auto file = fs::File::open(path);
    if(!file) {
        return std::nullopt;
    }
    char head[3];
    auto read = file->read(head);
    if(!read) {
        return std::nullopt;
    }
    return llvm::StringRef(head, *read) == byte_order_mark;
}

std::expected<void, FileError> write_text(llvm::StringRef path, llvm::StringRef text, bool bom) {
    auto file = fs::File::open(path, {.write = true, .truncate = true, .create = true});
    if(!file) {
        return failed(FileError::Operation::Write, path, file.error());
    }
    if(bom) {
        if(auto error = file->write(byte_order_mark)) {
            return failed(FileError::Operation::Write, path, error);
        }
    }
    if(auto error = file->write(text)) {
        return failed(FileError::Operation::Write, path, error);
    }
    if(auto error = file->close()) {
        return failed(FileError::Operation::Write, path, error);
    }
    return {};
}

std::expected<ObservedFile, FileError> read_observed(llvm::StringRef path, std::size_t padding) {
    auto file = fs::File::open(path);
    if(!file) {
        return failed(FileError::Operation::Read, path, file.error());
    }

    auto before = file->status();

    // The bytes must be a snapshot taken between the two fstats — a mapped
    // buffer would keep tracking the file after the post-fstat, unpairing
    // hash and stat.
    ObservedFile result;
    if(before && padding > 0) {
        // As far as the read takes a size on its word (/proc/kcore reports
        // 128 TiB); a larger file grows as it is read.
        result.text.reserve(std::min<std::uint64_t>(before->size, std::uint64_t{1} << 30) +
                            padding);
    }
    if(auto error = file->read_to_end(result.text)) {
        return failed(FileError::Operation::Read, path, error);
    }
    result.obs.hash = content_hash(result.text);
    result.text.erase(0, result.text.size() - without_bom(result.text).size());
    result.obs.utf8 = simdjson::validate_utf8(result.text.data(), result.text.size());

    auto after = file->status();
    if(!after) {
        return result;
    }
    result.obs.stamp = Stamp::of(*after);
    result.obs.paired = before && Stamp::of(*before) == result.obs.stamp;
    result.obs.reliable = result.obs.paired && stable_mtime(result.obs.stamp.mtime_ns);
    return result;
}

llvm::vfs::Status to_llvm(const fs::Status& status, llvm::StringRef name) {
    using llvm::sys::fs::file_type;
    auto type = [&] {
        switch(status.type) {
            case fs::FileType::Regular: return file_type::regular_file;
            case fs::FileType::Directory: return file_type::directory_file;
            case fs::FileType::Symlink: return file_type::symlink_file;
            case fs::FileType::Character: return file_type::character_file;
            case fs::FileType::Block: return file_type::block_file;
            case fs::FileType::Fifo: return file_type::fifo_file;
            case fs::FileType::Socket: return file_type::socket_file;
            case fs::FileType::Unknown: return file_type::type_unknown;
        }
        std::unreachable();
    }();
    // ReFS file IDs take all 128 bits.
    auto file =
        status.id.file_high == 0
            ? status.id.file
            : static_cast<std::uint64_t>(llvm::hash_combine(status.id.file, status.id.file_high));
    return llvm::vfs::Status(name,
                             llvm::sys::fs::UniqueID(status.id.device, file),
                             llvm::sys::TimePoint<>(status.mtime.time_since_epoch()),
                             0,
                             0,
                             status.size,
                             type,
                             llvm::sys::fs::all_all);
}

std::expected<fs::Status, std::error_code> StatusBatch::status(llvm::StringRef path) {
#ifdef _WIN32
    auto dir = path::parent(path);
    auto& directory = directories[dir];
    if(!directory.listed) {
        directory.asked += 1;
        if(directory.asked < list_after) {
            auto status = fs::status(path);
            // NTFS updates a directory entry's size and time only for the
            // link a write went through: a directory of hard links (Boost's
            // `b2 headers`) cannot be answered from its listing.
            if(status && status->links > 1) {
                directory.listed = true;
            }
            return status;
        }
        directory.listed = true;
        directory.entries = list_statuses(dir);
    }
    if(auto it = directory.entries.find(path::filename(path)); it != directory.entries.end()) {
        if(directory.checked || it->second.type != fs::FileType::Regular) {
            return it->second;
        }
        // A file system filter can list a file otherwise than a status of it
        // gives (transparent encryption: the size stored with its header).
        // Answered from such a listing, every check of a file would miss the
        // status its last read recorded, and read it again.
        directory.checked = true;
        auto status = fs::status(path);
        if(!status || Stamp::of(*status) != Stamp::of(it->second)) {
            directory.entries.clear();
        }
        return status;
    }
#endif
    return fs::status(path);
}

bool HiddenFiles::hides(llvm::StringRef path) const {
    if(dirs.empty()) {
        return false;
    }
    auto spelled = Spelling::absolute(path);
    for(auto& dir: dirs) {
        llvm::StringRef name = spelled;
        if(name.consume_front(dir.path) && name.consume_front("/") &&
           ranges::binary_search(dir.names, name, {}, [](llvm::StringRef hidden) {
               return hidden;
           })) {
            return true;
        }
    }
    return false;
}

llvm::ErrorOr<llvm::vfs::Status> View::status(const llvm::Twine& path) {
    llvm::SmallString<256> absolute;
    path.toVector(absolute);
    if(auto error = getUnderlyingFS().makeAbsolute(absolute)) {
        return error;
    }
    if(hidden.hides(absolute)) {
        return std::make_error_code(std::errc::no_such_file_or_directory);
    }
    auto status = statuses.status(absolute);
    if(!status) {
        return status.error();
    }
    return to_llvm(*status, path.str());
}

llvm::ErrorOr<std::unique_ptr<llvm::vfs::File>> View::openFileForRead(const llvm::Twine& path) {
    return open(path, true);
}

llvm::ErrorOr<std::unique_ptr<llvm::vfs::File>>
    View::openFileForReadBinary(const llvm::Twine& path) {
    return open(path, false);
}

char View::ID = 0;

View* find_view(llvm::vfs::FileSystem* fs) {
    if(auto* view = llvm::dyn_cast_or_null<View>(fs)) {
        return view;
    }
    if(auto* overlay = llvm::dyn_cast_or_null<llvm::vfs::OverlayFileSystem>(fs)) {
        for(auto it = overlay->overlays_begin(); it != overlay->overlays_end(); ++it) {
            if(auto* view = find_view(it->get())) {
                return view;
            }
        }
    }
    return nullptr;
}

void View::watch_content(llvm::StringRef path) {
    if(!watched_hashes) {
        watched_hashes = std::make_shared<llvm::StringMap<std::uint64_t>>();
    }
    watched_hashes->try_emplace(Spelling::absolute(path), 0);
}

std::optional<std::uint64_t> View::watched_hash(llvm::StringRef path) const {
    if(!watched_hashes) {
        return std::nullopt;
    }
    auto it = watched_hashes->find(Spelling::absolute(path));
    if(it == watched_hashes->end() || it->second == 0) {
        return std::nullopt;
    }
    return it->second;
}

llvm::ErrorOr<std::unique_ptr<llvm::vfs::File>> View::open(const llvm::Twine& path, bool source) {
    llvm::SmallString<256> absolute;
    path.toVector(absolute);
    if(auto error = getUnderlyingFS().makeAbsolute(absolute)) {
        return error;
    }
    if(hidden.hides(absolute)) {
        return std::make_error_code(std::errc::no_such_file_or_directory);
    }
    auto record_alias = [&](const Spelling& spelled, llvm::StringRef real) {
        if(real.empty() || llvm::StringRef(spelled) == real) {
            return;
        }
        std::string canonical = real.str();
        path::canonicalize(canonical);
        if(llvm::StringRef(spelled) != canonical &&
           llvm::StringRef(spelled.folded()) != canonical) {
            aliases.try_emplace(spelled, std::move(canonical));
        }
    };
    if(source) {
        auto status = statuses.status(absolute);
        if(!status) {
            return status.error();
        }
        if(auto kept = sources().find(absolute, *status)) {
            auto spelled = Spelling::absolute(absolute);
            record_alias(spelled, kept->real_name);
            if(watched_hashes) {
                if(auto it = watched_hashes->find(spelled); it != watched_hashes->end()) {
                    it->second = content_hash(kept->content->getBuffer());
                }
            }
            return std::make_unique<CachedSource>(path.str(), std::move(*kept));
        }
    }
    auto file = fs::File::open(absolute.str());
    if(!file) {
        return file.error();
    }
    std::string real_name;
    if(file->canonical(real_name)) {
        real_name.clear();
    }
    std::shared_ptr<llvm::StringMap<std::uint64_t>> watched;
    std::string watched_key;
    if(source) {
        auto spelled = Spelling::absolute(absolute);
        record_alias(spelled, real_name);
        if(watched_hashes && watched_hashes->contains(spelled)) {
            watched = watched_hashes;
            watched_key = spelled.str();
        }
    }
    return std::make_unique<DiskFile>(std::move(*file),
                                      path.str(),
                                      std::move(real_name),
                                      absolute.str().str(),
                                      source,
                                      std::move(watched),
                                      std::move(watched_key));
}

std::shared_ptr<const llvm::MemoryBuffer> keep_mapped(llvm::StringRef path) {
    return mapped().keep(path);
}

bool stable_mtime(std::int64_t mtime_ns) {
    auto now_ms =
        chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch())
            .count();
    return mtime_ns <= stat_baseline_before_ns(now_ms);
}

void warn_unreadable(const fs::Walk::Error& error) {
    if(error.code != std::errc::no_such_file_or_directory) {
        LOG_WARN("Cannot read directory {}: {}", error.path, error.code.message());
    }
}

}  // namespace clice::vfs
