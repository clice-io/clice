module clice;

import :feature.diagnostics;
import :feature.protocol;
import :server.client;
import :server.master;
import :server.served_project;
import :server.session;
import :support.json;
import :support.logging;
import :syntax.source_text;
import :syntax.token;
import :vfs.file_system;

namespace clice {

void LSPClient::forward_notify_messages() {
    if(!client_ready) {
        return;
    }
    auto first_seq = server.notify_seq - server.notify_log.size();
    for(auto seq = std::max(notify_cursor, first_seq); seq < server.notify_seq; seq += 1) {
        auto& message = server.notify_log[static_cast<std::size_t>(seq - first_seq)];
        if(message.kind == logging::NotifyKind::Guidance) {
            // A problem found again, a database reloaded with it still
            // there, is shown once; the log keeps every report.
            if(shown_guidance.insert(message.text).second) {
                peer.send_notification(protocol::ShowMessageParams{
                    .type = protocol::MessageType::Warning,
                    .message = message.text,
                });
            }
        } else {
            peer.send_notification(protocol::LogMessageParams{
                .type = protocol::MessageType::Error,
                .message = message.text,
            });
        }
    }
    notify_cursor = server.notify_seq;
}

/// Send the client a request without awaiting the reply. Peer
/// lifetime discipline as in the progress handshake: the peer outlives the
/// client, and teardown fails pending requests before run() returns. A
/// captureless coroutine lambda invoked immediately: parameters are copied
/// into the frame, captures would dangle.
template <typename Params>
static void fire_request(async::event_loop& loop, ipc::JSONPeer& peer, Params params) {
    loop.schedule([](ipc::JSONPeer* peer, Params request) -> async::task<> {
        // Hang detection: nothing waits on the answer; the bound only frees
        // the request of a client that never answers.
        co_await peer->send_request(request, {.timeout = chrono::milliseconds(3000)});
    }(&peer, std::move(params)));
}

/// Pushes `params`; a push that cannot be encoded is logged, not lost unseen.
static void publish_diagnostics(ipc::JSONPeer& peer,
                                const protocol::PublishDiagnosticsParams& params) {
    if(auto sent = peer.send_notification(params); !sent) {
        LOG_WARN("Cannot publish the diagnostics of {}: {}", params.uri, sent.error().message);
    }
}

codec::raw_value full_report(std::vector<protocol::Diagnostic> items) {
    return to_raw(protocol::RelatedFullDocumentDiagnosticReport{.items = std::move(items)});
}

codec::raw_value LSPClient::pull_report(const ServedProject& project,
                                        const Session& session,
                                        llvm::StringRef path) {
    // Of the session's text (finished_diagnostics).
    return full_report(to_client(project.finished_diagnostics(session), path, session.positions()));
}

std::vector<protocol::Diagnostic>
    LSPClient::to_client(llvm::ArrayRef<feature::FileDiagnostic> diagnostics,
                         llvm::StringRef path,
                         const PositionMap& positions) {
    // FIXME: another file a note points into is read when the diagnostic is
    // shown, as the compile read it from the disk; one that changed since
    // places the note off.
    llvm::StringMap<std::optional<SourceText>> disk;
    auto note_file = [&](llvm::StringRef note_path) -> std::optional<feature::NoteFile> {
        auto [it, inserted] = disk.try_emplace(note_path);
        if(inserted) {
            if(auto text = vfs::read_text(note_path)) {
                it->second.emplace(std::move(*text));
            }
        }
        if(!it->second) {
            return std::nullopt;
        }
        // The compile names a file by its identity; the editor knows it by
        // the name it opened it or its folder under.
        return feature::NoteFile{.shown = server.files.display_identity(note_path),
                                 .positions = it->second->positions()};
    };
    std::vector<protocol::Diagnostic> shaped;
    for(const auto& diagnostic: diagnostics) {
        shaped.push_back(feature::to_protocol(diagnostic,
                                              related_information,
                                              server.position_encoding,
                                              path,
                                              positions,
                                              note_file));
    }
    return shaped;
}

std::string LSPClient::divergence_message(const MasterServer::SecondName& second) {
    return std::format(
        "This file is also open as {}, which clice analyzes; edits here are not "
        "analyzed until the texts agree. Close one of the two.",
        server.files.display(second.buffer.path_id));
}

/// Compile the open documents a change left stale. On the loop's next turn:
/// the change may still be cascading (a request's own check invalidates the
/// document once more after the change it found), and would overtake a
/// compile started amid it.
static async::task<> compile_stale(MasterServer& server) {
    std::vector<std::shared_ptr<Session>> stale;
    for(auto& [path_id, document]: server.documents) {
        if(document.owner && document.owner->compiles(*document.session) &&
           !document.owner->current(path_id)) {
            stale.push_back(document.session);
        }
    }
    // A compile's own check may move a document to another project.
    for(auto& session: stale) {
        if(auto* document = server.find_document(session->path_id);
           document && document->owner && document->session == session) {
            document->owner->request_compile(session);
        }
    }
    co_return;
}

void LSPClient::refresh_diagnostics() {
    if(!pull_diagnostics) {
        server.loop.schedule(compile_stale(server));
        return;
    }
    // LIMITATION: a client pulling diagnostics without taking a refresh
    // (Neovim 0.10 and 0.11) shows what a compile of the same text changed —
    // after a dependency changed, a context switch, a crash — only at its
    // next pull, after the next edit.
    if(diagnostic_refresh) {
        // The client pulls every document again: no report it pulled is
        // one it holds any more.
        pulled.clear();
        fire_request(server.loop, peer, protocol::DiagnosticRefreshParams{});
    }
}

void LSPClient::refresh() {
    if(!client_ready) {
        return;
    }
    if(semantic_tokens_refresh) {
        fire_request(server.loop, peer, protocol::SemanticTokensRefreshParams{});
    }
    if(inlay_hint_refresh) {
        fire_request(server.loop, peer, protocol::InlayHintRefreshParams{});
    }
    if(folding_range_refresh) {
        fire_request(server.loop, peer, protocol::FoldingRangeRefreshParams{});
    }
}

void LSPClient::index_changed(llvm::ArrayRef<Fid> files) {
    if(ranges::any_of(files, [&](Fid file) { return index_served.contains(file); })) {
        refresh();
    }
}

void LSPClient::publish_second_name(MasterServer::Document& document,
                                    MasterServer::SecondName& second) {
    if(!client_ready) {
        return;
    }
    auto& first = *document.session;
    bool diverged = document.diverged(second);
    bool flipped = std::exchange(second.warned, diverged) != diverged;
    if(diverged && flipped) {
        peer.send_notification(protocol::ShowMessageParams{
            .type = protocol::MessageType::Warning,
            .message = divergence_message(second),
        });
    }
    if(pull_diagnostics) {
        if(flipped) {
            refresh_diagnostics();
        }
        return;
    }
    protocol::PublishDiagnosticsParams params;
    params.uri = feature::to_uri(second.name);
    params.version = second.buffer.version;
    auto* owner = document.owner;
    auto compiled = !diverged && owner ? owner->latest_at(first) : nullptr;
    if(diverged) {
        params.diagnostics = to_client({feature::file_warning(divergence_message(second))},
                                       second.name,
                                       second.buffer.positions());
    } else if(compiled) {
        params.diagnostics = to_client(owner->shown_diagnostics(first, *compiled->output),
                                       second.name,
                                       compiled->output->source->positions());
    } else if(!flipped) {
        // Shared once the owner's compile caught up with the text; until
        // then only a divergence warning is taken down.
        // FIXME: a crashed compile leaves no compile at the owner's version, so
        // a push client gets nothing at the second name's URI, the crash note
        // included.
        return;
    }
    publish_diagnostics(peer, params);
}

void LSPClient::retract_second_name(llvm::StringRef name) {
    if(client_ready && !pull_diagnostics) {
        peer.send_notification(protocol::PublishDiagnosticsParams{.uri = feature::to_uri(name)});
    }
}

void LSPClient::retract(Fid path_id) {
    // LSP versions are scoped to an open document: a reopen restarts
    // them, so a stale entry would misread the fresh document's first
    // compile as an unchanged-text recompile.
    pushed.erase(path_id);
    pulled.erase(path_id);
    sent_tokens.erase(path_id);
    index_served.erase(path_id);
    // Held back until the handshake completes: nothing was pushed, and
    // publishDiagnostics may not flow yet. A pulling client drops what it
    // pulled of a document it closed.
    if(client_ready && !pull_diagnostics) {
        publish_diagnostics(peer,
                            protocol::PublishDiagnosticsParams{
                                .uri = feature::to_uri(server.files.display(path_id)),
                            });
    }
    publish_configuration_files();
}

void LSPClient::moved(Fid path_id) {
    if(auto it = pushed.find(path_id); it != pushed.end()) {
        it->second.generation.reset();
    }
}

void LSPClient::publish_second_names(MasterServer::Document& document) {
    for(auto& second: document.second_names) {
        publish_second_name(document, second);
    }
}

void LSPClient::ask_for_restart() {
    if(!client_ready) {
        return;
    }
    if(restart_server) {
        if(!restart_asked && !server.restart_reasons.empty()) {
            restart_asked = true;
            fire_request(
                server.loop,
                peer,
                ext::RestartServerParams{.reason = server.restart_reasons.front().message});
        }
        return;
    }
    publish_configuration_files();
    for(auto& reason: server.restart_reasons) {
        if(reason.file.empty() && restarts_told.insert(reason.message).second) {
            LOG_GUIDANCE("{}; it applies once clice restarts", reason.message);
        }
    }
}

void LSPClient::push_output(ServedProject& project, const Session& session, bool compiled) {
    // Held back until the handshake completes (the LSP spec forbids
    // publishDiagnostics before the initialize response); the output stays
    // materialized in the latest compile and the initialized handler replays it.
    if(!client_ready) {
        return;
    }
    publish_configuration_files();
    auto latest = project.latest(session.path_id);
    if(!latest || !latest->output.has_value()) {
        return;
    }
    auto& output = *latest->output;
    auto& last = pushed[session.path_id];

    if(pull_diagnostics) {
        if(auto it = pulled.find(session.path_id);
           it != pulled.end() && it->second.version == session.version &&
           it->second.report !=
               llvm::xxh3_64bits(
                   pull_report(project, session, server.files.display(session.path_id)).data)) {
            refresh_diagnostics();
        }
    } else {
        protocol::PublishDiagnosticsParams params;
        params.uri = feature::to_uri(server.files.display(session.path_id));
        params.version = output.version;
        params.diagnostics = to_client(project.shown_diagnostics(session, output),
                                       server.files.display(session.path_id),
                                       output.source->positions());
        // A compile of the same text from the same inputs, as after an
        // eviction, shows what the client holds.
        auto published = std::tuple(output.version,
                                    latest->generation,
                                    llvm::xxh3_64bits(full_report(params.diagnostics).data));
        if(std::exchange(last.published, published) != published) {
            publish_diagnostics(peer, params);
            if(auto* document = server.find_document(session.path_id)) {
                publish_second_names(*document);
            }
        }
    }

    // Two cases make the client re-pull whole-document results it already
    // holds: results computed from the index served while this compile was
    // pending (their answers just got better; once asked, the client's next
    // pulls note what the index answers again), and a compile of unchanged text from
    // changed inputs — a context switch or a changed dependency reshapes
    // tokens (including their inactive regions), hints and folds with no
    // didChange to trigger the client's own re-pull. Edit-driven compiles
    // need neither: the client re-pulls on didChange and that pull awaits
    // the fresh AST; nor does a compile of the same text from the same
    // inputs, as after an eviction. A compile that failed before parsing
    // reshaped nothing.
    if(compiled && output.version.has_value() && !output.failed) {
        bool reshaped = last.version == output.version && last.generation != latest->generation;
        last.version = output.version;
        last.generation = latest->generation;
        if(index_served.erase(session.path_id) || reshaped) {
            refresh();
        }
    }
}

/// Where clang-tidy's warning `message` about its configuration shows in
/// `texts`, the .clang-tidy files the configuration was read from, nearest
/// first: the file and the range of the first name the message quotes that
/// one of them holds, longest first, as the option a warning is about is
/// longer than the value it quotes beside; else the top of the nearest.
static std::pair<std::size_t, LocalSourceRange>
    place_tidy_warning(llvm::StringRef message, llvm::ArrayRef<llvm::StringRef> texts) {
    assert(!texts.empty() &&
           "clang-tidy's defaults give no such warning: one comes of a .clang-tidy");
    llvm::SmallVector<llvm::StringRef> pieces;
    message.split(pieces, '\'');
    llvm::SmallVector<llvm::StringRef> quoted;
    for(std::size_t i = 1; i < pieces.size(); i += 2) {
        quoted.push_back(pieces[i]);
    }
    ranges::stable_sort(quoted, std::greater(), &llvm::StringRef::size);
    for(auto name: quoted) {
        for(std::size_t file = 0; file < texts.size(); file += 1) {
            if(auto at = texts[file].find(name); at != llvm::StringRef::npos) {
                auto begin = static_cast<std::uint32_t>(at);
                return {
                    file,
                    {begin, begin + static_cast<std::uint32_t>(name.size())}
                };
            }
        }
    }
    return {
        0,
        {0, 0}
    };
}

/// Each file's diagnostics go on its own URI: the user's clice.toml, a
/// project's and its local one, a .clang-tidy. The files are usually not
/// open in the editor — publishing to a closed file is fine, the client
/// shows it in the problems panel. A clice.toml gets a first publish as it
/// loads, so a clean load clears diagnostics from a previous (broken) state.
void LSPClient::publish_configuration_files() {
    if(!client_ready) {
        return;
    }
    // A file published before is published again: one that has nothing to
    // show any more clears what it showed.
    llvm::StringMap<std::vector<feature::FileDiagnostic>> by_file;
    for(auto& file: published_configuration_files) {
        by_file.try_emplace(file.getKey());
    }
    // The user's file is every project's, and a .clang-tidy every open
    // document's under it: a problem several of them find is listed once.
    auto add = [&](llvm::StringRef file, feature::FileDiagnostic diagnostic) {
        auto& listed = by_file[file];
        if(ranges::none_of(listed, [&](const feature::FileDiagnostic& other) {
               return feature::same_diagnostic(other, diagnostic);
           })) {
            listed.push_back(std::move(diagnostic));
        }
    };
    // An issue is at the file as loaded; one that changed since is about to
    // load again. One that is gone places its issues at the top.
    llvm::StringMap<SourceText> texts;
    auto text_of = [&](llvm::StringRef file) -> SourceText& {
        auto it = texts.find(file);
        if(it == texts.end()) {
            auto read = vfs::read_text(file);
            it = texts.try_emplace(file, read ? std::move(*read) : std::string()).first;
        }
        return it->second;
    };
    for(auto& project: server.projects) {
        for(auto& file: project->settings_files) {
            by_file.try_emplace(file.path);
        }
        for(auto& issue: project->settings_issues) {
            if(issue.file.empty()) {
                continue;
            }
            // Issue positions are 1-based, their columns counted in code
            // points. An unknown position (0) maps to the file top.
            auto positions = text_of(issue.file).positions();
            auto offset = [&](std::uint32_t line, std::uint32_t column) {
                return positions.offset_clamped(
                    {.line = line > 0 ? line - 1 : 0, .character = column > 0 ? column - 1 : 0},
                    PositionEncoding::UTF32);
            };
            add(issue.file,
                {
                    .range = {offset(issue.line, issue.column),
                              offset(issue.end_line, issue.end_column)},
                    .level = issue.severity == SettingsIssue::Severity::Error
                                 ? DiagnosticLevel::Error
                                 : DiagnosticLevel::Warning,
                    .message = issue.message,
            });
        }
    }
    // A client that restarts the server when asked is restarting it.
    for(auto& reason: server.restart_reasons) {
        if(restart_server || reason.file.empty()) {
            continue;
        }
        add(reason.file,
            {
                .level = DiagnosticLevel::Warning,
                .message = std::format("{}; it applies once clice restarts", reason.message),
            });
    }
    for(auto& [path_id, document]: server.documents) {
        auto compiled = document.owner ? document.owner->latest(path_id) : nullptr;
        if(!compiled || !compiled->output || compiled->output->tidy_warnings.empty()) {
            continue;
        }
        auto& output = *compiled->output;
        // By the name the user knows them: a build spelling a source with
        // `..` reaches its .clang-tidy so too.
        std::vector<std::string> files;
        std::vector<llvm::StringRef> contents;
        bool changed = false;
        for(auto& file: output.tidy_files) {
            auto& text = text_of(files.emplace_back(server.files.display_identity(file.path)));
            changed = changed || text.hash() != file.hash;
            contents.push_back(text.text());
        }
        // A compile that read a file since changed runs again, and its
        // warnings wait for it.
        if(changed) {
            continue;
        }
        auto& suppress = document.owner->project.settings.diagnostics.suppress;
        for(auto warning: output.tidy_warnings) {
            if(ranges::contains(suppress, warning.code)) {
                continue;
            }
            auto [file, range] = place_tidy_warning(warning.message, contents);
            warning.range = range;
            add(files[file], std::move(warning));
        }
    }

    for(auto& [file, diagnostics]: by_file) {
        protocol::PublishDiagnosticsParams params;
        params.uri = feature::to_uri(server.files.display_identity(file));
        if(!diagnostics.empty()) {
            params.diagnostics = to_client(diagnostics, file, text_of(file).positions());
        }
        // Called after every compile: an unchanged file is not pushed again.
        auto report = llvm::xxh3_64bits(full_report(params.diagnostics).data);
        auto [last, first] = published_configuration_files.try_emplace(file, report);
        if(first || std::exchange(last->second, report) != report) {
            publish_diagnostics(peer, params);
        }
    }
}

}  // namespace clice
