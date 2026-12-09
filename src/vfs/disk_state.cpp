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

bool DiskState::seen_missing(Fid fid) const {
    auto it = files.find(fid);
    return it != files.end() && !it->second.seen;
}

llvm::SmallVector<Fid> DiskState::take_changes() {
    changed.clear();
    return std::exchange(changes, {});
}

/// FIXME: every failed stat comes here, EACCES and EIO as well as ENOENT:
/// a directory unreadable for a moment reads as a delete (dependents
/// invalidated, the file's index entries withheld) and then as a change.
void DiskState::saw_missing(Fid fid) {
    saw(fid, std::nullopt, true);
}

void DiskState::observe(Fid fid, const DiskObservation& obs) {
    saw(fid, obs.hash, obs.reliable);
    if(obs.reliable) {
        files[fid].pair = Pair{.stamp = obs.stamp, .hash = obs.hash};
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
        return DiskObservation{.stamp = stamp, .hash = *hash, .paired = true, .reliable = true};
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
    auto hash = it->second.pair->hash;
    saw(fid, hash, true);
    return hash;
}

void DiskState::restore_pair(Fid fid, const Stamp& stamp, std::uint64_t hash) {
    if(!files.contains(fid)) {
        restored.try_emplace(fid, Pair{.stamp = stamp, .hash = hash});
    }
}

std::optional<std::uint64_t> DiskState::restored_hash(Fid fid, const Stamp& stamp) const {
    if(files.contains(fid)) {
        return std::nullopt;
    }
    auto it = restored.find(fid);
    if(it == restored.end() || it->second.stamp != stamp) {
        return std::nullopt;
    }
    return it->second.hash;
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
    auto before = changes.size();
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
        llvm::SmallVector<Fid> batch;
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
            auto& file = files.find(entry.fid)->second;
            if(file.queued != entry.at) {
                continue;
            }
            file.queued = Clock::time_point::max();
            if(file.due > at) {
                // Looked at since it was queued.
                schedule(entry.fid, file, file.due);
                continue;
            }
            batch.push_back(entry.fid);
        }
        if(batch.empty()) {
            return changes.size() - before;
        }
        ranges::sort(batch, {}, [&](Fid fid) { return path(fid); });
        StatusBatch statuses;
        for(auto [index, fid]: views::enumerate(batch)) {
            if(looked != 0 && Clock::now() >= deadline) {
                for(auto rest: views::drop(batch, index)) {
                    auto& file = files.find(rest)->second;
                    schedule(rest, file, file.due);
                }
                return changes.size() - before;
            }
            looked += 1;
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
    restored.erase(fid);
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
    changes.push_back(fid);
    if(changes.size() == 1 && on_change) {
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

void DiskState::schedule(Fid fid, File& file, Clock::time_point at) {
    file.due = at;
    enqueue(fid, file, at);
}

void DiskState::enqueue(Fid fid, File& file, Clock::time_point at) {
    if(policy(file).max == Clock::duration::zero() || at >= file.queued) {
        return;
    }
    file.queued = at;
    queue.push_back({.at = at, .fid = fid});
    ranges::push_heap(queue, ranges::greater{}, &Due::at);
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
