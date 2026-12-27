module clice;

import :vfs.file_table;

namespace clice {

namespace {

/// `path` in the workspace folder holding it, spelled the way the folder
/// shows; none outside every folder.
std::optional<std::string> in_folder(llvm::ArrayRef<FileTable::Folder> folders,
                                     llvm::StringRef path) {
    for(auto& folder: folders) {
        if(path::is_within(path, llvm::StringRef(folder.identity))) {
            auto rest = path.drop_front(folder.identity.size()).ltrim('/');
            return path::with_drive_of(Spelling(rest, folder.shown).str(), folder.written);
        }
        if(path::is_within(path, llvm::StringRef(folder.shown))) {
            return path::with_drive_of(path.str(), folder.written);
        }
    }
    return std::nullopt;
}

}  // namespace

std::pair<Fid, SpellingID> FileTable::intern_spelling(const Spelling& path) {
    // LIMITATION: ordinary regular files or non-symlink directories replaced
    // by symlinks mid-session stay on their original canonical fid until
    // restart, preserving zero overhead for non-symlink projects.
    if(auto it = alias_ids.find(path); it != alias_ids.end()) {
        auto sp = it->second;
        Fid fid;
        if(auto target = alias_targets.find(sp); target != alias_targets.end()) {
            fid = target->second;
        } else {
            fid = resolve_alias(sp);
        }
        default_alias.try_emplace(fid, sp);
        return {fid, sp};
    }
    if(auto it = canonical_ids.find(path); it != canonical_ids.end()) {
        return {it->second, SpellingID::canonical(it->second)};
    }
    CanonicalPath identity(path);
    auto fid = intern(CanonicalRef(identity));
    if(llvm::StringRef(path) == llvm::StringRef(identity)) {
        return {fid, SpellingID::canonical(fid)};
    }
    auto sp = intern_alias(path);
    alias_targets.insert_or_assign(sp, fid);
    default_alias.try_emplace(fid, sp);
    return {fid, sp};
}

std::pair<Fid, SpellingID> FileTable::rebind_spelling(const Spelling& path) {
    if(auto it = alias_ids.find(path); it != alias_ids.end()) {
        auto sp = it->second;
        auto fid = resolve_alias(sp);
        default_alias.try_emplace(fid, sp);
        return {fid, sp};
    }
    return intern_spelling(path);
}

Fid FileTable::intern(const Spelling& path) {
    if(auto it = alias_ids.find(path); it != alias_ids.end()) {
        auto sp = it->second;
        if(auto target = alias_targets.find(sp); target != alias_targets.end()) {
            return target->second;
        }
        return resolve_alias(sp);
    }
    if(auto it = canonical_ids.find(path); it != canonical_ids.end()) {
        return it->second;
    }
    CanonicalPath identity(path);
    auto fid = intern(CanonicalRef(identity));
    if(llvm::StringRef(path) != llvm::StringRef(identity)) {
        auto sp = intern_alias(path);
        alias_targets.insert_or_assign(sp, fid);
    }
    return fid;
}

SpellingID FileTable::intern_alias(const Spelling& path) {
    if(auto it = alias_ids.find(path); it != alias_ids.end()) {
        return it->second;
    }
    auto sp = SpellingID::alias(static_cast<std::uint32_t>(aliases.size()));
    auto saved = llvm::StringSaver(allocator).save(llvm::StringRef(path));
    aliases.push_back(saved);
    alias_ids.try_emplace(saved, sp);
    return sp;
}

Fid FileTable::intern_identity(const Spelling& canonical_path) {
    return intern(CanonicalRef(llvm::StringRef(canonical_path)));
}

Fid FileTable::intern(CanonicalRef identity) {
    auto [it, inserted] =
        canonical_ids.try_emplace(identity, Fid{static_cast<std::uint32_t>(spellings.size())});
    if(inserted) {
        // Null-terminated, so that resolve().data() is safe to use as
        // const char* (e.g. in MemoryBuffer::getFile which calls strlen).
        spellings.push_back(llvm::StringSaver(allocator).save(llvm::StringRef(identity)));
    }
    return it->second;
}

std::optional<Fid> FileTable::find(const Spelling& path) const {
    if(auto it = alias_ids.find(path); it != alias_ids.end()) {
        if(auto target = alias_targets.find(it->second); target != alias_targets.end()) {
            return target->second;
        }
    }
    if(auto it = canonical_ids.find(path); it != canonical_ids.end()) {
        return it->second;
    }
    if(auto it = canonical_ids.find(CanonicalPath(path)); it != canonical_ids.end()) {
        return it->second;
    }
    return std::nullopt;
}

SpellingID FileTable::find_spelling(const Spelling& path) const {
    if(auto it = alias_ids.find(path); it != alias_ids.end()) {
        return it->second;
    }
    if(auto it = canonical_ids.find(path); it != canonical_ids.end()) {
        return SpellingID::canonical(it->second);
    }
    return {};
}

Spelling FileTable::spelling(SpellingID id) const {
    assert(id.valid());
    if(id.is_alias()) {
        return Spelling::absolute(aliases[id.alias_index()]);
    }
    return Spelling(resolve(id.canonical_fid()));
}

SpellingID FileTable::default_spelling(Fid fid) const {
    if(auto it = default_alias.find(fid); it != default_alias.end()) {
        if(auto target = alias_targets.find(it->second);
           target != alias_targets.end() && target->second == fid) {
            return it->second;
        }
    }
    return SpellingID::canonical(fid);
}

Spelling FileTable::spelling(Fid fid) const {
    return spelling(default_spelling(fid));
}

RulePath rule_path(const FileTable& files, Fid fid) {
    return {files.resolve(fid), files.spelling(fid)};
}

RulePath rule_path(const FileTable& files, Fid fid, SpellingID sp) {
    return {files.resolve(fid), sp.valid() ? files.spelling(sp) : files.spelling(fid)};
}

Fid FileTable::resolve_alias(SpellingID alias) {
    assert(alias.is_alias());
    auto raw = aliases[alias.alias_index()];
    CanonicalPath identity(Spelling::absolute(raw));
    auto fid = intern(CanonicalRef(identity));
    if(llvm::StringRef(identity) != raw || fs::exists(raw)) {
        alias_targets.insert_or_assign(alias, fid);
        default_alias.try_emplace(fid, alias);
    } else {
        alias_targets.erase(alias);
    }
    return fid;
}

void FileTable::clear_alias(SpellingID alias) {
    assert(alias.is_alias());
    alias_targets.erase(alias);
}

std::string FileTable::display_identity(llvm::StringRef identity) {
    return display(intern(Spelling::absolute(identity)));
}

std::string FileTable::display(Fid fid) const {
    if(auto it = shown.find(fid); it != shown.end()) {
        return it->second;
    }
    auto identity = resolve(fid);
    if(auto inside = in_folder(folders, identity)) {
        return std::move(*inside);
    }
    // Folding `..` right after a link lands elsewhere than the build does.
    if(auto sp = default_spelling(fid); sp.is_alias()) {
        auto raw = aliases[sp.alias_index()];
        auto build = Spelling::absolute(raw).folded();
        if(build.str() == raw || CanonicalPath(build) == identity) {
            if(auto inside = in_folder(folders, build)) {
                return std::move(*inside);
            }
        }
    }
    return identity.str();
}

std::string FileTable::display(CanonicalRef identity) const {
    return in_folder(folders, identity).value_or(identity.str());
}

void FileTable::spell_root(llvm::StringRef root) {
    auto spelled = Spelling::absolute(root);
    CanonicalPath identity(spelled);
    auto opened = spelled.folded();
    bool names_folder = CanonicalPath(opened) == identity;
    auto shown = names_folder ? opened : Spelling(identity);
    auto written = names_folder ? root.str() : shown.str();
    folders.push_back(
        {std::move(identity), std::move(opened), std::move(shown), std::move(written)});
}

void FileTable::unspell_root(llvm::StringRef root) {
    auto opened = Spelling::absolute(root).folded();
    folders.erase(
        ranges::remove_if(folders, [&](const Folder& folder) { return folder.opened == opened; })
            .begin(),
        folders.end());
}

VersionID FileTable::intern_version(Fid fid, std::uint64_t content_hash) {
    auto [it, inserted] =
        version_ids.try_emplace({fid, content_hash},
                                VersionID{static_cast<std::uint32_t>(versions.size())});
    if(inserted) {
        versions.push_back(FileVersion{.fid = fid, .content_hash = content_hash});
    }
    return it->second;
}

vfs::DiskState::CheckResult FileTable::check_version(VersionID vid) {
    auto& version = this->version(vid);
    return disk.check(version.fid, version.content_hash);
}

Fid FileTable::check_alias(SpellingID alias, Fid expected) {
    return disk.check_alias(alias, expected);
}

bool inputs_hold(FileTable& files, const Inputs& snap, Fid any_text) {
    auto changed = [&](const Input& dep) {
        if(dep.alias.valid() && files.check_alias(dep.alias, dep.file) != dep.file) {
            return true;
        }
        // Gone at build time: reappearing is the change; still-missing
        // stays unchanged (see intern_inputs).
        if(dep.absent) {
            return files.disk.present(dep.file);
        }
        if(dep.file == any_text) {
            return false;
        }
        // No version names the consumed bytes: rebuild once to converge.
        if(!dep.version.valid()) {
            return true;
        }
        // Missing means gone now — a change, since the build saw the file.
        // Unreadable cannot prove the disk unchanged and counts as changed
        // — conservative, retried by the rebuild's capture.
        return files.check_version(dep.version) != vfs::DiskState::CheckResult::Fresh;
    };
    return ranges::count_if(snap, changed) == 0;
}

Inputs intern_inputs(FileTable& files,
                     llvm::ArrayRef<ReportedInput> deps,
                     std::int64_t started_at) {
    // Files whose mtime falls within the guard of the build start count as
    // "possibly modified during the build".
    auto baseline_before_ns = vfs::stat_baseline_before_ns(started_at);

    Inputs snap;
    snap.reserve(deps.size());
    vfs::StatusBatch statuses;
    for(const auto& file: deps) {
        auto& dep = snap.emplace_back();
        dep.file = files.intern(Spelling::absolute(file.path));
        if(!file.accessed.empty()) {
            auto accessed = Spelling::absolute(file.accessed);
            if(llvm::StringRef(accessed) != llvm::StringRef(files.resolve(dep.file))) {
                dep.alias = files.intern_alias(accessed);
                files.disk.consumed_alias(dep.alias, dep.file);
            }
        }
        auto hash = file.hash;

        // A place a failed lookup looked: the build saw nothing there,
        // whatever is there by now. The file table watches it from here on;
        // a file there is a change.
        if(file.absent) {
            dep.absent = true;
            files.disk.current(dep.file);
            continue;
        }

        auto status = statuses.status(file.path);
        if(!status) {
            // A file the build read that is gone already: record the
            // absence, reappearing counts as a change. Still-missing
            // deliberately counts as unchanged — flagging it would rebuild
            // on every check without ever converging, while the product is
            // the last remaining truth for the file (and dependents'
            // recovery is the DiskRemoved cascade's job, not this
            // snapshot's).
            dep.absent = true;
            files.disk.saw_missing(dep.file);
            continue;
        }

        if(hash == 0) {
            // The worker could not hash the consumed bytes: when nothing
            // else names them, the dep stays version-less and reads as
            // changed until the rebuild's capture retries.
            hash = files.disk.unchanged_hash(dep.file, *status, baseline_before_ns);
            if(hash == 0) {
                continue;
            }
        } else {
            files.disk.consumed(dep.file, hash);
        }

        dep.version = files.intern_version(dep.file, hash);
    }
    return snap;
}

std::optional<Input> current_input(FileTable& files, Fid file) {
    if(auto seen = files.disk.current(file)) {
        return Input{.file = file, .version = files.intern_version(file, seen->hash)};
    }
    if(files.disk.seen_missing(file)) {
        return Input{.file = file, .absent = true};
    }
    return std::nullopt;
}

void merge_inputs(Inputs& into, llvm::ArrayRef<const Inputs*> parts) {
    auto key = [](const Input& dep) {
        return std::tuple(dep.file.raw, dep.version.raw, dep.alias.raw, std::uint8_t(dep.absent));
    };
    llvm::DenseSet<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, std::uint8_t>> seen;
    for(auto& dep: into) {
        seen.insert(key(dep));
    }
    for(auto* part: parts) {
        for(auto& dep: *part) {
            if(seen.insert(key(dep)).second) {
                into.push_back(dep);
            }
        }
    }
}

}  // namespace clice
