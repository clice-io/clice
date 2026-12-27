module clice;

import :support.logging;
import :support.text;
import :vfs.disk_state;
import :vfs.path;

namespace clice::vfs {

std::optional<std::uint64_t> DiskState::seen_hash(Fid fid) const {
    auto it = files.find(fid);
    return it != files.end() ? it->second.seen : std::nullopt;
}

bool DiskState::seen_utf8(Fid fid) const {
    auto it = files.find(fid);
    return it == files.end() || it->second.seen_utf8;
}

bool DiskState::seen_missing(Fid fid) const {
    auto it = files.find(fid);
    return it != files.end() && !it->second.seen;
}

llvm::SmallVector<Fid> DiskState::take_changes() {
    changed.clear();
    return std::exchange(changes, {});
}

llvm::SmallVector<AliasChange> DiskState::take_alias_changes() {
    alias_changed_idx.clear();
    return std::exchange(alias_changes, {});
}

/// FIXME: every failed stat comes here, EACCES and EIO as well as ENOENT:
/// a directory unreadable for a moment reads as a delete (dependents
/// invalidated, the file's index entries withheld) and then as a change.
void DiskState::saw_missing(Fid fid) {
    saw(fid, std::nullopt, true);
    if(!aliases.empty()) {
        auto at = now();
        for(auto& [alias, entry]: aliases) {
            if(entry.target == fid) {
                schedule_alias(alias, entry, at);
            }
        }
    }
}

void DiskState::observe(Fid fid, const DiskObservation& obs) {
    saw(fid, obs.hash, obs.reliable);
    auto& file = files[fid];
    file.seen_utf8 = obs.utf8;
    if(obs.reliable) {
        file.pair = Pair{.stamp = obs.stamp, .hash = obs.hash, .utf8 = obs.utf8};
    }
}

std::optional<DiskObservation> DiskState::read(Fid fid) {
    auto observed = read_observed(path(fid));
    if(!observed) {
        // The file is there but could not be read: nothing is recorded,
        // and nothing is answered from the last look until a read succeeds.
        if(auto it = files.find(fid); it != files.end()) {
            it->second.due = std::min(it->second.due, now());
            it->second.looked.reset();
        }
        return std::nullopt;
    }
    observe(fid, observed->obs);
    return observed->obs;
}

std::optional<DiskObservation> DiskState::current(Fid fid) {
    auto status = fs::status(path(fid));
    if(!status) {
        saw_missing(fid);
        return std::nullopt;
    }
    return observe_for(fid, *status);
}

std::optional<DiskObservation> DiskState::observe_for(Fid fid, const fs::Status& status) {
    auto stamp = Stamp::of(status);
    if(auto hash = cached_hash(fid, stamp)) {
        return DiskObservation{.stamp = stamp,
                               .hash = *hash,
                               .paired = true,
                               .reliable = true,
                               .utf8 = seen_utf8(fid)};
    }
    return read(fid);
}

std::uint64_t DiskState::unchanged_hash(Fid fid,
                                        const fs::Status& status,
                                        std::int64_t baseline_before_ns) {
    auto stamp = Stamp::of(status);
    if(stamp.mtime_ns > baseline_before_ns) {
        return 0;
    }
    auto observed = observe_for(fid, status);
    return observed && observed->stamp == stamp ? observed->hash : 0;
}

std::optional<std::uint64_t> DiskState::cached_hash(Fid fid, const Stamp& stamp) {
    auto it = files.find(fid);
    if(it == files.end() || !it->second.pair || it->second.pair->stamp != stamp) {
        return std::nullopt;
    }
    auto pair = *it->second.pair;
    saw(fid, pair.hash, true);
    files[fid].seen_utf8 = pair.utf8;
    return pair.hash;
}

void DiskState::end_turn() {
    if(turn_looked != 0 && !turn_trusted) {
        measured_cost = turn_cost;
        if(measured_cost >= slow_turn) {
            auto cost_ms = chrono::duration_cast<chrono::milliseconds>(measured_cost).count();
            auto trust_ms = chrono::duration_cast<chrono::milliseconds>(trust()).count();
            LOG_PERF("disk", "looked={} cost_ms={} trust_ms={}", turn_looked, cost_ms, trust_ms);
            if(!told_slow) {
                told_slow = true;
                LOG_INFO(
                    "Looking at {} took {} ms: checks are slow here, and trust a look "
                    "for up to {} ms",
                    counted(turn_looked, "file", "files"),
                    cost_ms,
                    trust_ms);
            }
        }
    }
    turn_cost = {};
    turn_looked = 0;
    turn_trusted = false;
    turn_looks.clear();
    turn_aliases.clear();
    turn_statuses = {};
    turn_open = false;
}

async::task<> DiskState::end_turns(async::event_loop& loop) {
    auto before_io = async::prepare::create(loop);
    on_turn = [&before_io] {
        before_io.start();
    };
    auto clear_hook = llvm::make_scope_exit([this] { on_turn = {}; });
    while(true) {
        co_await before_io.wait();
        before_io.stop();
        end_turn();
    }
}

DiskState::CheckResult DiskState::check(Fid fid, std::uint64_t hash) {
    auto expected =
        hash != 0 ? std::optional(Look{.found = Look::Found::Read, .hash = hash}) : std::nullopt;
    auto look = turn_look(fid, expected);
    switch(look.found) {
        case Look::Found::Missing: return CheckResult::Missing;
        case Look::Found::Unreadable: return CheckResult::Unreadable;
        case Look::Found::Read: return look == expected ? CheckResult::Fresh : CheckResult::Stale;
    }
    std::unreachable();
}

bool DiskState::present(Fid fid) {
    return turn_look(fid, Look{.found = Look::Found::Missing}).found == Look::Found::Read;
}

Fid DiskState::check_alias(SpellingID alias, Fid expected) {
    assert(alias.is_alias());
    if(!on_turn) {
        end_turn();
    } else if(!turn_open) {
        turn_open = true;
        on_turn();
    }
    if(auto it = turn_aliases.find(alias); it != turn_aliases.end()) {
        return it->second;
    }
    if(auto last = trusted_alias(alias); last && *last == expected) {
        checks.trusted += 1;
        turn_trusted = turn_trusted || policy(aliases.find(alias)->second).kind == Kind::Workspace;
        if(shadow) {
            verify_alias(alias, *last);
        }
        return *last;
    }
    checks.looked += 1;
    auto started = now();
    auto resolved = look_alias(alias);
    turn_cost += now() - started;
    turn_looked += 1;
    turn_aliases.insert_or_assign(alias, resolved);
    return resolved;
}

void DiskState::consumed_alias(SpellingID alias, Fid target) {
    assert(alias.is_alias());
    auto [it, inserted] = aliases.try_emplace(alias);
    if(!inserted) {
        return;
    }
    auto& entry = it->second;
    entry.target = target;
    entry.root = alias_root_of(alias, target);
    entry.interval = policy(entry).min;
    schedule_alias(alias, entry, now() + entry.interval);
}

void DiskState::add_root(llvm::StringRef dir, Policy rule) {
    if(auto it = ranges::find(roots, dir, &Root::dir); it != roots.end()) {
        it->policy = rule;
    } else {
        roots.push_back({.dir = dir.str(), .policy = rule});
    }
    for(auto& [fid, file]: files) {
        if(path::is_within(path(fid), dir)) {
            // Under another policy the backoff starts over.
            file.root = root_of(path(fid));
            file.interval = policy(file).min;
            schedule(fid, file, std::min(file.due, now() + file.interval));
        }
    }
    for(auto& [alias, entry]: aliases) {
        if(path::is_within(alias_path(alias), dir) ||
           (entry.target.valid() && path::is_within(path(entry.target), dir))) {
            entry.root = alias_root_of(alias, entry.target);
            entry.interval = policy(entry).min;
            schedule_alias(alias, entry, std::min(entry.due, now() + entry.interval));
        }
    }
}

void DiskState::consumed(Fid fid, std::uint64_t hash) {
    if(!files.contains(fid)) {
        saw(fid, hash, false);
        files[fid].looked.reset();
    }
}

void DiskState::expire_under(llvm::StringRef dir) {
    auto at = now();
    for(auto& [fid, file]: files) {
        if(path::is_within(path(fid), dir)) {
            schedule(fid, file, at);
        }
    }
    for(auto& [alias, entry]: aliases) {
        if(path::is_within(alias_path(alias), dir) ||
           (entry.target.valid() && path::is_within(path(entry.target), dir))) {
            schedule_alias(alias, entry, at);
        }
    }
}

void DiskState::add_package(llvm::StringRef dir) {
    if(ranges::find(roots, dir, &Root::dir) != roots.end()) {
        return;
    }
    add_root(dir, package_policy);
    for(auto ancestor: path::ancestors(dir)) {
        auto history = path::join(ancestor, "conda-meta", "history");
        if(!fs::status(history)) {
            continue;
        }
        if(!environments.contains(ancestor)) {
            environments[ancestor] = watch(history, [this, environment = std::string(ancestor)] {
                expire_under(environment);
            });
        }
        break;
    }
}

std::size_t DiskState::tick(Clock::duration budget) {
    auto before = changes.size() + alias_changes.size();
    look_flags();

    // Due by the schedule's clock; the budget is wall time, and every tick
    // looks at one file at least.
    auto at = now();
    auto deadline = Clock::now() + budget;
    std::size_t looked = 0;
    std::size_t popped = 0;
    // Files are looked at in path order a batch at a time, so a directory
    // the batch asks about often enough is listed once (see StatusBatch).
    constexpr std::size_t batch_size = 256;
    while(true) {
        llvm::SmallVector<SpellingID> batch;
        while(batch.size() < batch_size && !queue.empty() && queue.front().at <= at) {
            // A burst of expiries leaves leftovers behind: discarding them
            // spends the budget too.
            if(popped != 0 && popped % batch_size == 0 && Clock::now() >= deadline) {
                break;
            }
            popped += 1;
            ranges::pop_heap(queue, ranges::greater{}, &Due::at);
            auto entry = queue.back();
            queue.pop_back();
            if(entry.id.is_alias()) {
                auto& alias = aliases.find(entry.id)->second;
                if(alias.queued != entry.at) {
                    continue;
                }
                alias.queued = Clock::time_point::max();
                if(alias.due > at) {
                    schedule_alias(entry.id, alias, alias.due);
                    continue;
                }
                batch.push_back(entry.id);
                continue;
            }
            auto fid = entry.id.canonical_fid();
            auto& file = files.find(fid)->second;
            if(file.queued != entry.at) {
                continue;
            }
            file.queued = Clock::time_point::max();
            if(file.due > at) {
                // Looked at since it was queued.
                schedule(fid, file, file.due);
                continue;
            }
            batch.push_back(entry.id);
        }
        if(batch.empty()) {
            return (changes.size() + alias_changes.size()) - before;
        }
        ranges::sort(batch, {}, [&](SpellingID id) {
            return id.is_alias() ? alias_path(id) : path(id.canonical_fid());
        });
        StatusBatch statuses;
        for(auto [index, id]: views::enumerate(batch)) {
            if(looked != 0 && Clock::now() >= deadline) {
                for(auto rest: views::drop(batch, index)) {
                    if(rest.is_alias()) {
                        auto& alias = aliases.find(rest)->second;
                        schedule_alias(rest, alias, alias.due);
                    } else {
                        auto fid = rest.canonical_fid();
                        auto& file = files.find(fid)->second;
                        schedule(fid, file, file.due);
                    }
                }
                return (changes.size() + alias_changes.size()) - before;
            }
            looked += 1;
            if(id.is_alias()) {
                look_alias(id);
                continue;
            }
            auto fid = id.canonical_fid();
            look_at(fid, statuses);
            if(auto& file = files.find(fid)->second; file.queued == Clock::time_point::max()) {
                // Nothing recorded: the read failed. Retry soon.
                enqueue(fid, file, at + policy(file).min);
            }
        }
    }
}

void DiskState::look(llvm::ArrayRef<Fid> fids) {
    auto sorted = ranges::to<llvm::SmallVector<Fid>>(fids);
    ranges::sort(sorted, {}, [&](Fid fid) { return path(fid); });
    sorted.erase(ranges::unique(sorted).begin(), sorted.end());
    StatusBatch statuses;
    for(auto fid: sorted) {
        look_at(fid, statuses);
    }
}

void DiskState::look_aliases(llvm::ArrayRef<SpellingID> ids) {
    auto sorted = ranges::to<llvm::SmallVector<SpellingID>>(ids);
    ranges::sort(sorted);
    sorted.erase(ranges::unique(sorted).begin(), sorted.end());
    for(auto alias: sorted) {
        if(alias.is_alias()) {
            look_alias(alias);
        }
    }
}

void DiskState::find_missing(llvm::ArrayRef<Fid> fids) {
    auto sorted = ranges::to<llvm::SmallVector<Fid>>(fids);
    ranges::sort(sorted, {}, [&](Fid fid) { return path(fid); });
    StatusBatch statuses;
    for(auto fid: sorted) {
        if(!statuses.status(path(fid))) {
            saw_missing(fid);
        }
    }
}

void DiskState::look_all() {
    look_flags();
    look(ranges::to<llvm::SmallVector<Fid>>(
        views::transform(files, [](auto& entry) { return entry.first; })));
    look_aliases(ranges::to<llvm::SmallVector<SpellingID>>(
        views::transform(aliases, [](auto& entry) { return entry.first; })));
}

std::shared_ptr<const Flag> DiskState::watch(std::string path, std::function<void()> on_change) {
    auto watch = std::make_shared<Watch>(Watch{
        .flag = {.path = std::move(path)},
        .on_change = std::move(on_change),
    });
    watch->flag.look();
    watches.push_back(watch);
    return std::shared_ptr<const Flag>(watch, &watch->flag);
}

void DiskState::saw(Fid fid, std::optional<std::uint64_t> hash, bool stable) {
    auto [it, first] = files.try_emplace(fid);
    auto& file = it->second;
    if(first) {
        file.root = root_of(path(fid));
    }
    auto previous = std::exchange(file.seen, hash);
    bool moved = !first && previous != hash;
    file.looked = now();
    if(!hash) {
        file.pair.reset();
        file.seen_utf8 = true;
    }
    if(turn_open) {
        turn_looks.insert_or_assign(fid,
                                    hash ? Look{.found = Look::Found::Read, .hash = *hash}
                                         : Look{.found = Look::Found::Missing});
    }
    auto& rule = policy(file);
    file.interval = first || moved || !stable ? rule.min : std::min(file.interval * 2, rule.max);
    schedule(fid, file, now() + file.interval);
    if(!moved || !changed.insert(fid).second) {
        return;
    }
    bool was_empty = changes.empty() && alias_changes.empty();
    changes.push_back(fid);
    if(was_empty && on_change) {
        on_change();
    }
}

DiskState::Look DiskState::turn_look(Fid fid, std::optional<Look> expected) {
    if(!on_turn) {
        end_turn();
    } else if(!turn_open) {
        turn_open = true;
        on_turn();
    }
    if(auto it = turn_looks.find(fid); it != turn_looks.end()) {
        return it->second;
    }
    // Trust only confirms: a stale last look must never stand for a change
    // the disk may not hold (a build may have read newer bytes than it).
    if(auto last = trusted(fid); last && last == expected) {
        checks.trusted += 1;
        turn_trusted = turn_trusted || policy(files.find(fid)->second).kind == Kind::Workspace;
        if(shadow) {
            verify(fid, *last);
        }
        return *last;
    }
    checks.looked += 1;
    auto started = now();
    Look look{.found = Look::Found::Missing};
    if(auto status = turn_statuses.status(path(fid)); !status) {
        saw_missing(fid);
    } else if(auto obs = observe_for(fid, *status)) {
        look = {.found = Look::Found::Read, .hash = obs->hash};
    } else {
        look.found = Look::Found::Unreadable;
    }
    turn_cost += now() - started;
    turn_looked += 1;
    turn_looks.try_emplace(fid, look);
    return look;
}

DiskState::Clock::duration DiskState::trust() const {
    if(measured_cost < slow_turn) {
        return {};
    }
    return std::min(measured_cost * 10, longest_trust);
}

std::optional<DiskState::Look> DiskState::trusted(Fid fid) {
    auto it = files.find(fid);
    if(it == files.end()) {
        return std::nullopt;
    }
    auto& file = it->second;
    if(policy(file).kind == Kind::Package ? file.due <= now()
                                          : !file.looked || now() - *file.looked >= trust()) {
        return std::nullopt;
    }
    if(!file.seen) {
        return Look{.found = Look::Found::Missing};
    }
    return Look{.found = Look::Found::Read, .hash = *file.seen};
}

void DiskState::verify(Fid fid, const Look& found) {
    Look truth{.found = Look::Found::Missing};
    if(auto status = fs::status(path(fid))) {
        auto& pair = files.find(fid)->second.pair;
        if(pair && pair->stamp == Stamp::of(*status)) {
            truth = {.found = Look::Found::Read, .hash = pair->hash};
        } else if(auto observed = read_observed(path(fid))) {
            truth = {.found = Look::Found::Read, .hash = observed->obs.hash};
        } else {
            return;
        }
    }
    if(truth != found) {
        auto describe = [](const Look& look) {
            return look.found == Look::Found::Missing ? std::string("missing")
                                                      : std::format("hash {:016x}", look.hash);
        };
        LOG_ANOMALY(StaleTrust,
                    "{} was trusted as {} but holds {}",
                    path(fid),
                    describe(found),
                    describe(truth));
    }
}

void DiskState::verify_alias(SpellingID alias, Fid found) {
    auto p = alias_path(alias);
    auto status = fs::status(p);
    auto& entry = aliases.find(alias)->second;
    if(!status) {
        if(found.valid()) {
            LOG_ANOMALY(StaleTrust, "{} was trusted as {} but is missing", p, path(found));
        }
        return;
    }
    bool target_missing = false;
    if(entry.target.valid()) {
        if(auto fit = files.find(entry.target); fit != files.end() && !fit->second.seen) {
            target_missing = true;
        }
    }
    if(!target_missing && status->links <= 1 && entry.target_id == status->id) {
        return;
    }
    auto actual = CanonicalPath(Spelling::absolute(p));
    llvm::StringRef expected = found.valid() ? path(found) : llvm::StringRef();
    if(llvm::StringRef(actual) != expected) {
        LOG_ANOMALY(StaleTrust, "{} was trusted as {} but resolves to {}", p, expected, actual);
    }
}

std::uint32_t DiskState::root_of(llvm::StringRef path) const {
    auto found = no_root;
    for(auto [index, root]: views::enumerate(roots)) {
        if(path::is_within(path, root.dir) &&
           (found == no_root || root.dir.size() > roots[found].dir.size())) {
            found = static_cast<std::uint32_t>(index);
        }
    }
    return found;
}

std::uint32_t DiskState::alias_root_of(SpellingID alias, Fid target) const {
    if(auto found = root_of(alias_path(alias)); found != no_root) {
        return found;
    }
    return target.valid() ? root_of(path(target)) : no_root;
}

void DiskState::schedule(Fid fid, File& file, Clock::time_point at) {
    file.due = at;
    enqueue(fid, file, at);
}

void DiskState::enqueue(Fid fid, File& file, Clock::time_point at) {
    if(policy(file).max == Clock::duration::zero() || at >= file.queued) {
        return;
    }
    file.queued = at;
    queue.push_back({.at = at, .id = SpellingID::canonical(fid)});
    ranges::push_heap(queue, ranges::greater{}, &Due::at);
}

void DiskState::schedule_alias(SpellingID alias, Alias& entry, Clock::time_point at) {
    entry.due = at;
    enqueue_alias(alias, entry, at);
}

void DiskState::enqueue_alias(SpellingID alias, Alias& entry, Clock::time_point at) {
    if(policy(entry).max == Clock::duration::zero() || at >= entry.queued) {
        return;
    }
    entry.queued = at;
    queue.push_back({.at = at, .id = alias});
    ranges::push_heap(queue, ranges::greater{}, &Due::at);
}

std::optional<Fid> DiskState::trusted_alias(SpellingID alias) {
    auto it = aliases.find(alias);
    if(it == aliases.end() || !it->second.looked) {
        return std::nullopt;
    }
    auto& entry = it->second;
    if(policy(entry).kind == Kind::Package ? entry.due <= now()
                                           : now() - *entry.looked >= trust()) {
        return std::nullopt;
    }
    return entry.target;
}

void DiskState::record_alias_change(SpellingID alias, Fid old_target, Fid new_target) {
    bool was_empty = changes.empty() && alias_changes.empty();
    auto [it, inserted] = alias_changed_idx.try_emplace({alias, old_target}, alias_changes.size());
    if(inserted) {
        alias_changes.push_back(
            {.spelling = alias, .old_target = old_target, .new_target = new_target});
    } else {
        alias_changes[it->second].new_target = new_target;
    }
    if(was_empty && on_change) {
        on_change();
    }
}

Fid DiskState::look_alias(SpellingID alias) {
    assert(alias.is_alias());
    auto p = alias_path(alias);
    auto [it, first] = aliases.try_emplace(alias);
    auto& entry = it->second;
    auto status = fs::status(p);
    Fid resolved;
    std::optional<fs::FileID> new_id;
    if(status) {
        new_id = status->id;
        bool target_missing = false;
        if(entry.target.valid()) {
            if(auto fit = files.find(entry.target); fit != files.end() && !fit->second.seen) {
                target_missing = true;
            }
        }
        if(!first && entry.target.valid() && !target_missing && status->links <= 1 &&
           entry.target_id == new_id) {
            resolved = entry.target;
        } else if(resolve_alias_fn) {
            resolved = resolve_alias_fn(alias);
        }
    } else if(clear_alias_fn) {
        clear_alias_fn(alias);
    }
    if(first) {
        entry.root = alias_root_of(alias, resolved);
    }
    auto previous = std::exchange(entry.target, resolved);
    entry.target_id = new_id;
    bool moved = !first && previous != resolved;
    bool first_look = first || !entry.looked;
    entry.looked = now();
    if(turn_open) {
        turn_aliases.insert_or_assign(alias, resolved);
    }
    auto& rule = policy(entry);
    entry.interval = first_look || moved ? rule.min : std::min(entry.interval * 2, rule.max);
    schedule_alias(alias, entry, now() + entry.interval);
    if(moved) {
        record_alias_change(alias, previous, resolved);
    }
    return resolved;
}

void DiskState::look_flags() {
    // An owner may watch or drop flags when it hears of a change.
    watches.erase(
        ranges::remove_if(watches,
                          [](const std::weak_ptr<Watch>& watch) { return watch.expired(); })
            .begin(),
        watches.end());
    llvm::SmallVector<std::shared_ptr<Watch>> live;
    for(auto& watch: watches) {
        live.push_back(watch.lock());
    }
    for(auto& watch: live) {
        if(watch->flag.look() && watch->on_change) {
            watch->on_change();
        }
    }
}

void DiskState::look_at(Fid fid, StatusBatch& statuses) {
    if(auto status = statuses.status(path(fid)); !status) {
        saw_missing(fid);
    } else {
        observe_for(fid, *status);
    }
}

bool Flag::look() {
    auto status = fs::status(path);
    auto now = status ? std::optional(Stamp::of(*status)) : std::nullopt;
    std::optional<std::uint64_t> found;
    if(now && hashed == now) {
        found = hash;
    } else {
        hashed.reset();
        if(status && status->type != fs::FileType::Directory) {
            if(auto observed = read_observed(path)) {
                found = observed->obs.hash;
                if(observed->obs.reliable) {
                    hashed = observed->obs.stamp;
                }
            }
        }
    }
    bool moved = std::exchange(stamp, now) != now;
    return std::exchange(hash, found) != found || moved;
}

}  // namespace clice::vfs
