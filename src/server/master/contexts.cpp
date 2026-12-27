module clice;

import :feature.protocol;
import :project.command;
import :project.project;
import :server.client;
import :server.master;
import :server.served_project;
import :settings.settings;
import :support.logging;
import :vfs.path;

namespace clice {

/// The protocol's form of a listed context.
static ext::ContextItem to_item(const FileTable& files, ListedContext listed) {
    return {
        .label = std::move(listed.label),
        .description = std::move(listed.description),
        .uri = feature::to_uri(files.display(listed.file)),
        .occurrence = listed.occurrence,
        .command_hash = std::move(listed.command_hash),
    };
}

const MasterServer::ChoiceEntry* MasterServer::choice(Fid path_id) const {
    auto it = choices.find(path_id);
    return it != choices.end() ? &it->second : nullptr;
}

void MasterServer::load_choices(ServedProject& project) {
    bool dropped = false;
    for(auto& [file, saved]: project.project.saved_choices()) {
        auto [it, inserted] = choices.try_emplace(file);
        auto& entry = it->second;
        // Of two projects that saved a choice for one file, the deeper root
        // wins.
        if(!inserted && entry.project->project.root.size() >= project.project.root.size()) {
            dropped = true;
            continue;
        }
        if(!inserted) {
            LOG_INFO("Both {} and {} saved a context choice for {}; the deeper one stands",
                     entry.project->project.root,
                     project.project.root,
                     files.resolve(file));
            auto* other = entry.project;
            entry = {};
            save_choices(*other);
        }
        bool active = project.project.choice_holds(file, saved);
        entry = {.choice = std::move(saved), .project = &project, .active = active};
    }
    if(dropped) {
        save_choices(project);
    }
}

void MasterServer::reload_choices(ServedProject& project) {
    auto& edited = project.project.choices.edited;
    llvm::SmallVector<Fid> stale;
    for(auto& [file, entry]: choices) {
        if(entry.project == &project && !edited.contains(file)) {
            stale.push_back(file);
        }
    }
    for(auto file: stale) {
        choices.erase(file);
    }
    bool dropped = false;
    for(auto& [file, saved]: project.project.saved_choices()) {
        if(edited.contains(file)) {
            continue;
        }
        auto [it, inserted] = choices.try_emplace(file);
        auto& entry = it->second;
        if(!inserted && entry.project->project.root.size() >= project.project.root.size()) {
            dropped = true;
            continue;
        }
        if(!inserted) {
            LOG_INFO("Both {} and {} saved a context choice for {}; the deeper one stands",
                     entry.project->project.root,
                     project.project.root,
                     files.resolve(file));
            auto* other = entry.project;
            entry = {};
            save_choices(*other);
        }
        bool active = project.project.choice_holds(file, saved);
        entry = {.choice = std::move(saved), .project = &project, .active = active};
    }
    if(dropped || !edited.empty()) {
        save_choices(project);
    }
}

bool MasterServer::recheck_choice(Fid path_id) {
    auto it = choices.find(path_id);
    if(it == choices.end()) {
        return false;
    }
    auto& entry = it->second;
    bool active = entry.project->project.choice_holds(path_id, entry.choice);
    if(active == entry.active) {
        return false;
    }
    LOG_INFO("The context choice for {} {}",
             files.resolve(path_id),
             active ? "holds again" : "no longer holds; it waits, inactive");
    entry.active = active;
    return true;
}

void MasterServer::save_choices(ServedProject& project) {
    llvm::SmallVector<std::pair<Fid, const ContextChoice*>> saved;
    for(auto& [file, entry]: choices) {
        if(entry.project == &project) {
            saved.emplace_back(file, &entry.choice);
        }
    }
    project.project.save_choices(saved);
}

void MasterServer::forget_choices(ServedProject& project) {
    llvm::SmallVector<Fid> files;
    for(auto& [file, entry]: choices) {
        if(entry.project == &project) {
            files.push_back(file);
        }
    }
    for(auto file: files) {
        choices.erase(file);
    }
}

std::uint64_t MasterServer::context_epoch() {
    // Each project's epoch only grows, so their sum moves with any of them
    // while the projects stay the same.
    std::uint64_t sum = 0;
    for(auto& project: projects) {
        sum += project->project.context_epoch();
    }
    if(std::pair(projects_generation, sum) != context_seen) {
        context_seen = {projects_generation, sum};
        context_generation += 1;
    }
    return context_generation;
}

ext::QueryContextResult MasterServer::query_contexts(Fid path_id,
                                                     const ext::QueryContextParams& params) {
    constexpr std::size_t page_size = 10;
    auto epoch = context_epoch();
    auto offset = static_cast<std::size_t>(std::max(0, params.offset.value_or(0)));
    if(epoch != listings_epoch) {
        listings.clear();
        listings_epoch = epoch;
    }
    auto [it, inserted] = listings.try_emplace(path_id);
    auto& items = it->second;
    if(offset == 0 || inserted) {
        auto& owner = owner_of(path_id);
        items = owner.project.list_contexts(path_id);
        for(auto& project: projects) {
            if(project.get() == &owner) {
                continue;
            }
            for(auto& item: project->project.list_contexts(path_id)) {
                if(ranges::none_of(items, [&](const ListedContext& known) {
                       return known.same_context(item);
                   })) {
                    items.push_back(std::move(item));
                }
            }
        }
    }
    ext::QueryContextResult result{.total = static_cast<int>(items.size()), .epoch = epoch};
    for(auto i = offset; i < std::min(offset + page_size, items.size()); i += 1) {
        result.contexts.push_back(to_item(files, items[i]));
    }
    return result;
}

async::task<ext::SwitchContextResult>
    MasterServer::switch_context(Fid path_id,
                                 Fid context_path_id,
                                 ext::SwitchContextParams params) {
    ext::SwitchContextResult result;
    // A choice made against an outdated listing may reference contexts
    // that no longer exist — make the client re-query.
    if(params.epoch && *params.epoch != context_epoch()) {
        result.stale = true;
        co_return result;
    }

    // The project offering the chosen item: the file's own first, then the
    // others, in the order query_contexts listed them.
    auto owner = owner_of(path_id).shared_from_this();
    auto offers = [&](ServedProject& project) -> async::task<bool> {
        // The listing counts the places the host's compile enters the file
        // by its include tree.
        ContextChoice wanted{.host = context_path_id};
        co_await project.project.resolve_with_trees(path_id, [&] {
            return project.command_request(path_id, &wanted);
        });
        ListedContext listed{
            .file = context_path_id,
            .occurrence = params.occurrence,
            .command_hash = params.command_hash,
        };
        co_return ranges::any_of(
            project.project.list_contexts(path_id),
            [&](const ListedContext& item) { return item.same_context(listed); });
    };
    auto target = owner;
    if(!co_await offers(*owner)) {
        target.reset();
        // Copied: a project may come or go while a tree is taken.
        auto candidates = projects;
        for(auto& project: candidates) {
            if(co_await offers(*project)) {
                target = project;
                break;
            }
        }
        if(!target) {
            co_return result;
        }
    }
    // A choice applies to an open document; one closed meanwhile keeps the
    // choice it had, and a folder removed meanwhile takes none.
    auto* document = find_document(path_id);
    if(!document || !document->owner || !ranges::contains(projects, target)) {
        co_return result;
    }
    auto* previous = choice(path_id) ? choice(path_id)->project : nullptr;
    // Of the listed items only the file's own entries name the file itself.
    choices[path_id] = {
        .choice = {.host = context_path_id != path_id ? context_path_id : Fid{},
                   .occurrence = params.occurrence,
                   .base = params.command_hash.value_or("")},
        .project = target.get(),
    };
    target->project.choices.edited.insert(path_id);
    save_choices(*target);
    if(previous && previous != target.get()) {
        previous->project.choices.edited.insert(path_id);
        save_choices(*previous);
    }
    if(document->owner != target.get()) {
        change_owner(*document, *target);
    } else {
        target->choice_changed(*document->session);
    }
    // A context choice asks for the context-pure AST view; the merged
    // index cannot give it (union entries).
    target->start_compiling(path_id);
    replace_shown(*document);
    result.success = true;
    co_return result;
}

/// How clice/currentContext names where a command comes from.
static std::string_view source_name(CommandSource source) {
    switch(source) {
        case CommandSource::Database: return "database";
        case CommandSource::Host: return "host";
        case CommandSource::Default: return "default";
        case CommandSource::Borrowed: return "borrowed";
        case CommandSource::Fallback: return "fallback";
    }
    std::unreachable();
}

async::task<ext::CurrentContextResult> MasterServer::current_context(Fid path_id) {
    ext::CurrentContextResult result;
    auto* document = find_document(path_id);
    if(!document || !document->owner) {
        result.epoch = context_epoch();
        co_return result;
    }
    auto owner = document->owner->shared_from_this();
    auto& project = owner->project;
    auto& command = result.command.emplace();
    // As the document's compile does, with the tree of the host it waits
    // for: the compile in flight takes the same one.
    auto resolution = co_await project.resolve_with_trees(path_id, [&] {
        return owner->command_request(path_id);
    });
    command.directory = resolution.directory;
    // The command line as its database or rule writes it, but for what
    // only the build reads, the rules applied, rather than the frontend's
    // the compile gets: the one a user recognizes.
    auto sp = resolution.ref.spelling.valid() ? resolution.ref.spelling
                                              : project.file_table.default_spelling(path_id);
    auto file = project.file_table.spelling(sp).str();
    for(auto* argument: project.commands.render_full(resolution.ref.command, file)) {
        command.arguments.emplace_back(argument);
    }
    command.source = source_name(resolution.ref.source);
    auto from = resolution.host.valid() ? resolution.host : resolution.candidate.from();
    if(from.valid()) {
        command.from = feature::to_uri(project.file_table.display(from));
    }
    if(!resolution.query_failure.empty()) {
        command.query_failure = std::move(resolution.query_failure);
    }
    auto* active = owner->active_choice(path_id);
    result.automatic = active == nullptr;
    result.other_contexts = shows_other_contexts(path_id);
    if(auto item = project.current_context_item(path_id, resolution)) {
        result.context = to_item(files, std::move(*item));
    }
    if(auto* entry = choice(path_id); entry && !entry->active) {
        auto& waiting = entry->choice;
        auto chosen = waiting.host.valid() ? waiting.host : path_id;
        auto shown = files.display(chosen);
        result.inactive_choice = ext::ContextItem{
            .label = std::string(path::filename(shown)),
            .description = shown,
            .uri = feature::to_uri(shown),
            .occurrence = waiting.occurrence,
            .command_hash = waiting.base.empty() ? std::nullopt : std::optional(waiting.base),
        };
    }
    result.epoch = context_epoch();
    co_return result;
}

ext::SwitchContextResult MasterServer::reset_context(Fid path_id) {
    auto* document = find_document(path_id);
    if(!document || !document->owner) {
        return {};
    }
    auto it = choices.find(path_id);
    if(it == choices.end()) {
        if(!document->owner->project.writer_lock) {
            document->owner->project.choices.edited.insert(path_id);
        }
        return {.success = true};
    }
    auto* project = it->second.project;
    choices.erase(it);
    project->project.choices.edited.insert(path_id);
    save_choices(*project);
    auto& owner = *document->owner;
    if(auto& to = document_owner(path_id); &to != &owner) {
        change_owner(*document, to);
    } else {
        owner.choice_changed(*document->session);
    }
    replace_shown(*document);
    return {.success = true};
}

ext::SwitchContextResult MasterServer::show_other_contexts(Fid path_id, bool show) {
    auto* document = find_document(path_id);
    auto* owner = document ? document->owner : nullptr;
    // A project that never compiles answers from its index alone, which
    // merges every context.
    if(!show && owner && owner->readonly(path_id) == ReadonlyMode::On) {
        return {};
    }
    bool changed = shows_other_contexts(path_id) != show;
    other_contexts_choices[path_id] = show;
    if(!changed) {
        return {.success = true};
    }
    // The file's own context alone is its AST's, as a context choice is.
    if(!show && owner) {
        owner->start_compiling(path_id);
    }
    if(client) {
        client->refresh();
    }
    return {.success = true};
}

bool MasterServer::shows_other_contexts(Fid path_id) {
    if(auto it = other_contexts_choices.find(path_id); it != other_contexts_choices.end()) {
        return it->second;
    }
    auto& owner = owner_of(path_id);
    return owner.project.rules.other_contexts(rule_path(owner.project.file_table, path_id));
}

}  // namespace clice
