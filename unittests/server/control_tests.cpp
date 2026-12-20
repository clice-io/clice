module;

#ifndef _WIN32
#include <signal.h>
#include <unistd.h>
#endif

module clice;

import :server.control;
import :support.process;
import :unittests.utils;
import :unittests.utils.temp_dir;
import :vfs.path;

namespace clice::testing {
namespace {

#ifndef _WIN32
ZEST_SUITE(ControlChannel, zest::LoopFixture) {

ZEST_CASE(SocketMovesToTemp) {
    // A socket's path holds about a hundred bytes: a cache directory
    // deeper than that keeps none, and a client reaches the server at the
    // name it is given instead.
    TempDir tmp;
    auto cache_dir = tmp.path(std::string(120, 'c'));
    auto listener = control::listen(cache_dir, loop);
    ZASSERT(listener.has_value());
    auto temp = temp_root();
    ZASSERT(temp.has_value());
    ZEXPECT(path::parent(listener->name) == *temp);
    ZEXPECT(!listener->name.starts_with(cache_dir));
    zest::FatalHook cleanup{[&] { fs::remove(listener->name); }};

    auto accepted = [&]() -> async::task<> {
        auto connection = co_await listener->acceptor.accept();
        ZEXPECT(connection.has_value());
    };
    auto connected = [&]() -> async::task<> {
        auto connection = co_await async::pipe::connect(listener->name, loop);
        ZEXPECT(connection.has_value());
    };
    run(accepted(), connected());
    fs::remove(listener->name);
}

ZEST_CASE(SocketOwnerOnly) {
    TempDir tmp;
    auto listener = control::listen(tmp.root, loop);
    ZASSERT(listener.has_value());
    ZEXPECT(listener->name == tmp.path("server.sock"));
    auto status = fs::status(listener->name);
    ZASSERT(status);
    ZEXPECT(status->type == fs::FileType::Socket);
    ZEXPECT(status->permissions == 0600);
}

ZEST_CASE(LeaseForwardsTargetedSigint) {
    // Targeted kill(pid, SIGINT) (si_code == SI_USER) must reach the wrapped
    // child regardless of whether stdin is a terminal or a pipe.
    TempDir tmp;
    auto ready = tmp.path("ready");
    std::string script = std::format("touch \"{}\" && exec sleep 30", ready);
    std::vector<std::string> cmd = {"/bin/sh", "-c", script};

    std::atomic<bool> done{false};
    std::thread sender([&] {
        while(!done.load(std::memory_order_relaxed) && !fs::exists(ready)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if(!done.load(std::memory_order_relaxed)) {
            ::kill(::getpid(), SIGINT);
        }
    });
    int code = control::run_with_lease(std::nullopt, cmd);
    done.store(true, std::memory_order_relaxed);
    sender.join();
    ZEXPECT(code == 128 + SIGINT);
}

};  // ZEST_SUITE(ControlChannel)
#endif

}  // namespace
}  // namespace clice::testing
