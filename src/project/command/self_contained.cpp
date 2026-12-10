module clice;

import :command.file_kind;
import :project.command;
import :project.project;
import :settings.rules;
import :vfs.disk_state;

namespace clice {

std::optional<bool> Project::self_contained(const SelfContainmentKey& key,
                                            bool open,
                                            Inputs* read) {
    auto& files = file_table;
    // An X-macro list and the like compile only inside their includer.
    if(is_context_header_path(files.resolve(key.first))) {
        return false;
    }
    if(auto declared = rules.self_contained(rule_path(files, key.first))) {
        return declared;
    }
    auto* entry = hosting.self_containment.lookup(files, key);
    if(!entry) {
        return std::nullopt;
    }
    // A result the other side does not take is kept for it. The editor's
    // resolutions look at the disk through what the file table saw last, as
    // they read the buffer, not the file.
    if(open) {
        auto seen = files.disk.seen_hash(key.first);
        if(!seen || *seen != files.version(entry->result.disk).content_hash) {
            return std::nullopt;
        }
    } else if(files.check_version(entry->result.text) != vfs::DiskState::CheckResult::Fresh) {
        return std::nullopt;
    }
    if(read) {
        read->append(entry->inputs.begin(), entry->inputs.end());
    }
    return entry->result.self_contained;
}

void Project::commit_self_containment(const SelfContainmentKey& key,
                                      bool self_contained,
                                      VersionID text,
                                      Inputs inputs) {
    auto disk = current_input(file_table, key.first);
    hosting.self_containment.commit(
        key,
        {
            .self_contained = self_contained,
            .text = text,
            // A header gone from disk holds no result.
            .disk = disk && disk->version.valid() ? disk->version : text,
        },
        std::move(inputs));
    // The context a comparison synthesized serves nothing any more.
    if(self_contained) {
        hosting.contexts.forget(key.first);
    }
    mark_precompiled_dirty();
}

void Project::forget_self_containment(const SelfContainmentKey& key) {
    hosting.self_containment.forget(key);
    mark_precompiled_dirty();
}

bool Project::header_saved(const SelfContainmentKey& key, VersionID text, bool errs) {
    auto* entry = hosting.self_containment.find(key);
    if(!entry) {
        return false;
    }
    mark_precompiled_dirty();
    if(entry->result.self_contained && errs) {
        forget_self_containment(key);
        return true;
    }
    entry->result.text = text;
    entry->result.disk = text;
    return false;
}

}  // namespace clice
