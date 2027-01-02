module clice;

import :project.background;

namespace clice {

static void move_ranked_to_front(std::span<Fid> slice,
                                 const llvm::SmallDenseMap<Fid, std::size_t, 16>& rank) {
    auto rest = ranges::stable_partition(slice, [&](Fid id) { return rank.contains(id); });
    ranges::sort(slice.begin(), rest.begin(), {}, [&](Fid id) { return rank.find(id)->second; });
}

void ReindexQueue::record(Fid id, Work work) {
    seq += 1;
    auto [it, _] = entries.try_emplace(id);
    auto& entry = it->second;
    entry.latest_seq = seq;

    if(work.kind == ReindexKind::Rebuild) {
        entry.content_seq = seq;
        entry.requeues = 0;
    }

    if(!entry.pending) {
        entry.pending = work;
        pending_count += 1;
    } else {
        if(work.kind == ReindexKind::Rebuild) {
            entry.pending->kind = ReindexKind::Rebuild;
        }
        entry.pending->diagnostics = entry.pending->diagnostics || work.diagnostics;
    }

    if(queued_files.insert(id).second) {
        order.push_back(id);
    }
}

void ReindexQueue::move_to_front(llvm::ArrayRef<Fid> files) {
    llvm::SmallDenseMap<Fid, std::size_t, 16> rank;
    for(auto [i, file]: views::enumerate(files)) {
        if(queued(file)) {
            rank.try_emplace(file, i);
            moved_files.insert(file);
        }
    }
    if(rank.empty()) {
        return;
    }
    auto pending = std::span(order);
    move_ranked_to_front(pending.subspan(position, pass_end - position), rank);
    move_ranked_to_front(pending.subspan(pass_end), rank);
}

void ReindexQueue::compact_order() {
    std::vector<Fid> live;
    live.reserve(pending_count);
    for(std::size_t i = position; i < order.size(); i += 1) {
        auto id = order[i];
        if(queued(id)) {
            live.push_back(id);
        } else {
            queued_files.erase(id);
            moved_files.erase(id);
        }
    }
    order = std::move(live);
    position = 0;
    pass_end = 0;
}

std::size_t ReindexQueue::begin_pass(llvm::function_ref<bool(Fid)> first) {
    compact_order();
    auto rest = ranges::stable_partition(order.begin(), order.end(), [&](Fid id) {
        return moved_files.contains(id);
    });
    ranges::stable_partition(rest.begin(), order.end(), first);
    pass_end = order.size();
    return pass_end;
}

std::optional<ReindexQueue::TakenReindex> ReindexQueue::take_next() {
    while(position < pass_end) {
        auto id = order[position];
        position += 1;
        queued_files.erase(id);
        moved_files.erase(id);
        auto it = entries.find(id);
        if(it == entries.end() || !it->second.pending) {
            continue;
        }
        auto work = *it->second.pending;
        it->second.pending.reset();
        pending_count -= 1;
        TakenReindex taken{.id = id, .seq = it->second.latest_seq, .work = work};
        it->second.dispatched = taken;
        return taken;
    }
    return std::nullopt;
}

void ReindexQueue::end_pass() {
    compact_order();
    assert((pending_count > 0 || queued_files.empty()) &&
           "a drained queue must leave no unconsumed place");
}

ReindexQueue::FinishOutcome ReindexQueue::finish(const TakenReindex& taken,
                                                 bool preserve_diagnostics) {
    auto it = entries.find(taken.id);
    if(it == entries.end() || !it->second.dispatched || it->second.dispatched->seq != taken.seq) {
        return FinishOutcome::Dropped;
    }
    it->second.dispatched.reset();
    if(it->second.pending) {
        if(preserve_diagnostics) {
            it->second.pending->diagnostics = true;
        }
        return FinishOutcome::Superseded;
    }
    entries.erase(it);
    return FinishOutcome::Finished;
}

bool ReindexQueue::outdated(const TakenReindex& taken) const {
    auto it = entries.find(taken.id);
    if(it == entries.end() || !it->second.dispatched || it->second.dispatched->seq != taken.seq) {
        return true;
    }
    return it->second.content_seq > taken.seq;
}

ReindexQueue::FailureResult ReindexQueue::on_dispatch_failure(const TakenReindex& taken,
                                                              Failure failure) {
    auto it = entries.find(taken.id);
    if(it == entries.end() || !it->second.dispatched || it->second.dispatched->seq != taken.seq) {
        return {.decision = FailureDecision::Dropped, .wake_through = taken.seq};
    }
    auto& entry = it->second;
    entry.dispatched.reset();

    // A newer Rebuild recording already superseded this dispatch: preserve
    // the newer pending work and its fresh retry budget untouched.
    if(entry.content_seq > taken.seq) {
        return {.decision = FailureDecision::Outdated, .wake_through = taken.seq};
    }

    if(failure == Failure::Crashed ||
       (failure == Failure::Lost && entry.requeues >= max_requeues)) {
        // Giving up abandons this entry, including any same-generation Check
        // follow-up queued during the flight, and wakes waiters up through the
        // entry's latest sequence.
        auto wake_through = entry.latest_seq;
        if(entry.pending) {
            pending_count -= 1;
        }
        entries.erase(it);
        return {.decision = FailureDecision::GaveUp, .wake_through = wake_through};
    }

    if(failure == Failure::Lost) {
        entry.requeues += 1;
    }

    // Merge the failed dispatch's work back into `pending` with a fresh
    // sequence while preserving `content_seq` and `requeues`.
    seq += 1;
    entry.latest_seq = seq;
    if(!entry.pending) {
        entry.pending = taken.work;
        pending_count += 1;
    } else {
        if(taken.work.kind == ReindexKind::Rebuild) {
            entry.pending->kind = ReindexKind::Rebuild;
        }
        entry.pending->diagnostics = entry.pending->diagnostics || taken.work.diagnostics;
    }
    if(queued_files.insert(taken.id).second) {
        order.push_back(taken.id);
    }
    return {.decision = FailureDecision::Requeued, .wake_through = taken.seq};
}

void ReindexQueue::clear(Fid id) {
    if(auto it = entries.find(id); it != entries.end()) {
        if(it->second.pending) {
            pending_count -= 1;
        }
        entries.erase(it);
    }
}

}  // namespace clice
