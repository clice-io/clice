module clice;

import :index.project_index;
import :index.shard;
import :index.database.writer_lock;
import :project.background;
import :server.control;
import :server.master;
import :server.served_project;
import :support.logging;
import :support.process;
import :vfs.path;

namespace clice::control {

namespace {

using ipc::RequestResult;
using RequestContext = ipc::JSONPeer::RequestContext;

/// How long a server may take to accept the connection and answer its
/// status: one answering that much late is taken for hung.
chrono::milliseconds answer_bound() {
    return chrono::milliseconds(env_integer("CLICE_TEST_CONTROL_WAIT_MS").value_or(10'000));
}

/// How long a pause or lease acquisition may wait for the server to cancel
/// in-flight work and become idle (above WorkerScheduler::cancel_grace).
chrono::milliseconds pause_bound() {
    return chrono::milliseconds(env_integer("CLICE_TEST_CONTROL_WAIT_MS").value_or(30'000));
}

struct ConnectionState {
    std::optional<BackgroundIndex::Lease> lease;
};

template <typename Params>
using ResponseOf = typename ipc::protocol::RequestTraits<Params>::Result;

template <typename Params>
async::task<> exchange(ipc::JSONPeer& peer,
                       const index::ServerEndpoint& endpoint,
                       Params params,
                       std::optional<chrono::milliseconds> request_timeout,
                       std::expected<ResponseOf<Params>, AskError>& out) {
    // Hang detection: a server that does not answer its status is taken for
    // hung.
    if(auto status = co_await peer.send_request(StatusParams{}, {.timeout = answer_bound()});
       !status) {
        out = std::unexpected(AskError{
            .message = std::format("the clice server (pid {}) does not answer", endpoint.pid),
            .unanswered = true});
        peer.close();
        co_return;
    }
    ipc::request_options opts;
    if(request_timeout) {
        // Hang detection: callers with a bound (pause/resume) cannot block
        // forever if the server stalls after answering status.
        opts.timeout = *request_timeout;
    }
    // LIMITATION: `clice/index` has no bound because a pass may take as long
    // as the build has units.
    auto result = co_await peer.send_request(std::move(params), opts);
    if(result) {
        out = std::move(*result);
    } else {
        bool timed_out = request_timeout.has_value() &&
                         result.error().code ==
                             static_cast<protocol::integer>(protocol::ErrorCode::RequestCancelled);
        out = std::unexpected(AskError{
            .message = timed_out ? std::format("the clice server (pid {}) did not finish in time",
                                               endpoint.pid)
                                 : std::format("request failed: {}", result.error().message),
            .unanswered = timed_out});
    }
    peer.close();
}

template <typename Params>
async::task<std::expected<ResponseOf<Params>, AskError>>
    ask(const index::ServerEndpoint& endpoint,
        Params params,
        std::optional<chrono::milliseconds> request_timeout = std::nullopt) {
    auto& loop = async::event_loop::current();
    // Hang detection: a server that does not accept is taken for hung.
    auto connected =
        co_await async::with_timeout(async::pipe::connect(endpoint.socket, loop), answer_bound());
    if(connected.is_cancelled()) {
        co_return std::unexpected(AskError{
            .message = std::format("the clice server (pid {}) does not answer", endpoint.pid),
            .unanswered = true});
    }
    if(!connected.has_value()) {
        co_return std::unexpected(
            AskError{.message = std::format("cannot connect to the clice server (pid {}) at {}",
                                            endpoint.pid,
                                            endpoint.socket)});
    }
    ipc::JSONPeer peer(loop, std::make_unique<ipc::StreamTransport>(std::move(*connected)));
    std::expected<ResponseOf<Params>, AskError> out =
        std::unexpected(AskError{.message = "the clice server closed the connection"});
    // The exchange ends the reading: a server that stopped answering never
    // closes its end.
    co_await async::when_any(peer.run(),
                             exchange(peer, endpoint, std::move(params), request_timeout, out));
    co_return out;
}

async::task<> forward_signal(int signum, async::process& proc, bool forward) {
    auto watcher = async::signal::create();
    if(!watcher || watcher->start(signum).has_error()) {
        co_return;
    }
    while(true) {
        auto fired = co_await watcher->wait();
        if(fired.has_error()) {
            co_return;
        }
        if(forward) {
            proc.kill(signum);
        }
    }
}

async::task<int> run_leased(const std::optional<index::ServerEndpoint>& endpoint,
                            llvm::ArrayRef<std::string> command) {
    auto& loop = async::event_loop::current();
    std::unique_ptr<ipc::JSONPeer> peer;
    async::task_group<> lease_tasks;

    auto drop_lease = [&]() -> async::task<> {
        if(!peer) {
            co_return;
        }
        peer->close();
        co_await lease_tasks.join();
        peer.reset();
    };

    if(endpoint) {
        // Hang detection: a server that does not accept is taken for hung.
        auto connected = co_await async::with_timeout(async::pipe::connect(endpoint->socket, loop),
                                                      answer_bound());
        if(connected.is_cancelled()) {
            LOG_WARN("the clice server (pid {}) does not answer; running command without pausing",
                     endpoint->pid);
        } else if(!connected.has_value()) {
            LOG_WARN(
                "cannot connect to the clice server (pid {}) at {}; running command without "
                "pausing",
                endpoint->pid,
                endpoint->socket);
        } else {
            peer = std::make_unique<ipc::JSONPeer>(
                loop,
                std::make_unique<ipc::StreamTransport>(std::move(*connected)));
            lease_tasks.spawn(peer->run());
            // Hang detection: a server that does not answer status is taken for hung.
            auto status = co_await peer->send_request(StatusParams{}, {.timeout = answer_bound()});
            if(!status) {
                LOG_WARN(
                    "the clice server (pid {}) does not answer; running command without "
                    "pausing",
                    endpoint->pid);
                co_await drop_lease();
            } else {
                // Hang detection: bound lease acquisition so a stalled server cannot
                // block the wrapped command indefinitely.
                auto paused = co_await peer->send_request(PauseParams{.lease = true},
                                                          {.timeout = pause_bound()});
                if(!paused) {
                    LOG_WARN(
                        "the clice server (pid {}) could not pause ({}); running command "
                        "without pausing",
                        endpoint->pid,
                        paused.error().message);
                    co_await drop_lease();
                }
            }
        }
    }

    async::process::options opts;
    opts.program = command.front();
    opts.args.assign(command.begin() + 1, command.end());
    opts.streams = {
        async::process::stdio::inherit(),
        async::process::stdio::inherit(),
        async::process::stdio::inherit(),
    };
    opts.creation = {.process_group = false, .keep_signals = true};

    auto spawned = async::process::spawn(opts, loop);
    if(!spawned) {
        LOG_ERROR("Failed to run {}: {}", opts.program, spawned.error().message());
        co_await drop_lease();
        co_return spawned.error() == async::error::no_such_file_or_directory ? 127 : 126;
    }

    async::task_group<> signals;
#ifdef _WIN32
    // Console Ctrl+C already reaches the child directly; watch it so this
    // wrapper stays alive until the child finishes before closing the lease.
    signals.spawn(forward_signal(SIGINT, spawned->proc, false));
    signals.spawn(forward_signal(SIGTERM, spawned->proc, true));
    signals.spawn(forward_signal(sys::sighup, spawned->proc, true));
#else
    // On a terminal, Ctrl+C is already delivered to the foreground process
    // group (which the child shares); forward SIGINT only when non-interactive
    // so a single Ctrl+C never delivers two SIGINTs to the child.
    signals.spawn(forward_signal(SIGINT, spawned->proc, !sys::is_console(0)));
    signals.spawn(forward_signal(SIGTERM, spawned->proc, true));
    signals.spawn(forward_signal(sys::sighup, spawned->proc, true));
#endif

    auto status = co_await spawned->proc.wait();
    signals.cancel();
    co_await signals.join();
    co_await drop_lease();

    if(!status) {
        LOG_ERROR("Failed waiting for {}: {}", opts.program, status.error().message());
        co_return 1;
    }
    if(status->term_signal != 0) {
        co_return 128 + status->term_signal;
    }
    co_return static_cast<int>(status->code);
}

void register_requests(ServedProject& srv,
                       ipc::JSONPeer& peer,
                       std::shared_ptr<ConnectionState> state) {
    peer.on_request([](RequestContext&, const StatusParams&) -> RequestResult<StatusParams> {
        co_return StatusResult{};
    });
    peer.on_request([&srv, &peer, state = std::move(state)](
                        RequestContext&,
                        const PauseParams& params) -> RequestResult<PauseParams> {
        auto& background = srv.project.background_index;
        if(params.lease) {
            if(peer.ended()) {
                co_return PauseResult{};
            }
            if(!state->lease) {
                state->lease.emplace(background.acquire_lease());
            }
        } else {
            background.set_manual_pause(true);
        }
        co_await background.wait_idle();
        co_return PauseResult{};
    });
    peer.on_request([&srv](RequestContext&, const ResumeParams&) -> RequestResult<ResumeParams> {
        srv.project.background_index.set_manual_pause(false);
        co_return ResumeResult{};
    });
    peer.on_request([&srv](RequestContext&,
                           const IndexParams& params) -> RequestResult<IndexParams> {
        auto active = srv.project.rules.configuration();
        if(params.configuration != active) {
            co_await async::fail(ipc::Error{
                std::format("the running clice server indexes configuration '{}', not '{}'",
                            std::string_view(active),
                            params.configuration)});
        }
        auto& background = srv.project.background_index;
        if(background.lease_count() > 0) {
            co_await async::fail(ipc::Error{
                "background indexing is paused by an active lease; wait for it to finish"});
        }
        // Build changes arrive through the databases' poll; a request right
        // after a compile_commands.json edit must see the new units.
        srv.project.file_table.disk.look_flags();
        srv.reload_databases(/*force=*/true);
        // Indexing would fill the old build's index while a --fresh answer
        // then opens the new one's.
        if(srv.project.databases_moved()) {
            co_await async::fail(ipc::Error{
                "the compilation databases of the running clice server now resolve to another "
                "build, which it opens once it restarts"});
        }
        auto members = srv.project.members();
        if(members.empty()) {
            co_await async::fail(ipc::Error{
                "nothing to index: the running clice server's build has no translation units"});
        }
        IndexResult result;
        llvm::SmallVector<Fid> files;
        for(auto member: members) {
            if(background.enqueue(member, ReindexReason::DepsOnly)) {
                files.push_back(member);
            }
        }
        auto gen = background.pause_generation();
        if(!background.start_one_off()) {
            co_await async::fail(
                ipc::Error{"background indexing cannot run right now (paused by an active lease or "
                           "stopped)"});
        }
        // Wait for the whole drain-and-persist lifecycle (including any
        // requeue or compaction-triggered follow-up passes).
        co_await background.wait_idle();
        if(background.pause_generation() != gen) {
            co_await async::fail(ipc::Error{"indexing was paused before completion"});
        }
        if(srv.project.has_unsaved_state()) {
            co_await srv.project.save();
        }
        if(srv.project.has_unsaved_state()) {
            co_await async::fail(
                ipc::Error{"part of the index could not be persisted; see the server log"});
        }
        // Not current after the pass: the attempt failed, or the serving
        // side vetoed it (an open buffer diverged from the disk) and the
        // shard still describes older bytes.
        // LIMITATION: only the members themselves are checked, not what
        // they include: with a member open (its run vetoed) and a header it
        // includes changed on disk, the run succeeds without the header's
        // new symbols; later queries list the header as stale.
        for(auto file: files) {
            auto* shard = srv.project.index.shard(file);
            auto disk = srv.project.file_table.disk.current(file);
            bool current = shard && disk && shard->content_hash() == disk->hash;
            if(!current) {
                result.failed.emplace_back(srv.project.file_table.display(file));
            }
        }
        co_return result;
    });
}

}  // namespace

std::expected<IndexResult, AskError> request_index(const index::ServerEndpoint& endpoint,
                                                   llvm::StringRef configuration) {
    auto [ended] = async::run(ask(endpoint, IndexParams{.configuration = configuration.str()}));
    return std::move(*ended);
}

std::expected<void, AskError> request_pause(const index::ServerEndpoint& endpoint) {
    auto [ended] = async::run(ask(endpoint, PauseParams{.lease = false}, pause_bound()));
    if(!*ended) {
        return std::unexpected(std::move(ended->error()));
    }
    return {};
}

std::expected<void, AskError> request_resume(const index::ServerEndpoint& endpoint) {
    auto [ended] = async::run(ask(endpoint, ResumeParams{}, answer_bound()));
    if(!*ended) {
        return std::unexpected(std::move(ended->error()));
    }
    return {};
}

int run_with_lease(const std::optional<index::ServerEndpoint>& endpoint,
                   llvm::ArrayRef<std::string> command) {
    auto [rc] = async::run(run_leased(endpoint, command));
    return *rc;
}

std::expected<Listener, std::string> listen(llvm::StringRef cache_dir, async::event_loop& loop) {
    std::string name;
    // One name per project: a server serves several.
    static unsigned serial = 0;
#ifdef _WIN32
    // The default DACL of a pipe lets other users read it alone, never
    // write a request.
    name = std::format(R"(\\.\pipe\clice-{}-{})", sys::pid(), serial);
    serial += 1;
#else
    // sun_path holds 104 bytes on macOS, 108 on Linux.
    constexpr std::size_t socket_path_max = 100;
    name = path::join(cache_dir, "server.sock");
    if(name.size() >= socket_path_max) {
        // The temporary directory is the user's alone, as the socket must be.
        auto temp = temp_root();
        if(!temp) {
            return std::unexpected(std::format("no place for its socket: {}", temp.error()));
        }
        name = path::join(*temp, std::format("{}-{}.sock", sys::pid(), serial));
        serial += 1;
    }
    // A server that died left its socket: the writer lock this one holds
    // says nothing listens there.
    fs::remove(name);
#endif
    auto acceptor = async::pipe::listen(name, {.no_truncate = true}, loop);
    if(!acceptor) {
        return std::unexpected(
            std::format("cannot listen on {}: {}", name, acceptor.error().message()));
    }
#ifndef _WIN32
    // Connecting takes writing the socket: its user's alone.
    fs::set_permissions(name, 0600);
#endif
    return Listener{.acceptor = std::move(*acceptor), .name = std::move(name)};
}

async::task<> serve(ServedProject& project, async::pipe::acceptor acceptor) {
    struct Connection {
        std::unique_ptr<ipc::JSONPeer> peer;
        std::shared_ptr<ConnectionState> state;
    };

    using Connections = std::list<Connection>;
    auto run = [](ipc::JSONPeer* peer,
                  std::shared_ptr<ConnectionState> state,
                  Connections& connections,
                  Connections::iterator pos) -> async::task<> {
        auto watch_eof = [](ipc::JSONPeer& p,
                            std::shared_ptr<ConnectionState> st) -> async::task<> {
            co_await p.wait_ended();
            st->lease.reset();
            p.close();
        };
        co_await async::when_all(peer->run(), watch_eof(*peer, std::move(state)));
        LOG_INFO("Control client disconnected");
        connections.erase(pos);
    };

    auto& loop = async::event_loop::current();
    Connections connections;
    co_await async::with_task_group([&](async::task_group<>& group) -> async::task<> {
        while(true) {
            auto connection = co_await acceptor.accept();
            if(!connection.has_value()) {
                break;
            }
            LOG_INFO("Control client connected");
            auto transport = std::make_unique<ipc::StreamTransport>(std::move(*connection));
            auto peer = std::make_unique<ipc::JSONPeer>(loop, std::move(transport));
            auto state = std::make_shared<ConnectionState>();
            auto* raw = peer.get();
            register_requests(project, *raw, state);
            auto pos = connections.emplace(connections.end(),
                                           Connection{.peer = std::move(peer), .state = state});
            group.spawn(run(raw, std::move(state), connections, pos));
        }
    });
}

}  // namespace clice::control
