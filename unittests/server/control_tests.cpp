module;

#ifndef _WIN32
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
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
    auto fifo = tmp.path("ready");
    ZASSERT(::mkfifo(fifo.c_str(), 0600) == 0);
    std::string script = std::format("echo x > \"{}\" && exec sleep 30", fifo);
    std::vector<std::string> cmd = {"/bin/sh", "-c", script};

    std::atomic<bool> done{false};
    std::thread sender([&] {
        int fd = ::open(fifo.c_str(), O_RDONLY);
        if(fd >= 0) {
            char byte = 0;
            [[maybe_unused]] auto n = ::read(fd, &byte, 1);
            ::close(fd);
        }
        if(!done.load(std::memory_order_relaxed)) {
            ::kill(::getpid(), SIGINT);
        }
    });
    int code = control::run_with_lease(std::nullopt, cmd);
    done.store(true, std::memory_order_relaxed);
    if(int wfd = ::open(fifo.c_str(), O_WRONLY | O_NONBLOCK); wfd >= 0) {
        ::close(wfd);
    }
    sender.join();
    ZEXPECT(code == 128 + SIGINT);
}

};  // ZEST_SUITE(ControlChannel)
#endif

}  // namespace
}  // namespace clice::testing
