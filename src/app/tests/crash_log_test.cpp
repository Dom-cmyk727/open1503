#include <doctest/doctest.h>

#ifndef _WIN32
#include "../src/crash_log.hpp"

#include <sys/wait.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;
namespace cl = anno::app::crash_log;

namespace {
std::string text(const fs::path& p) {
    std::ifstream in(p);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}
struct Dir {
    fs::path path;
    Dir() {
        std::string t = (fs::temp_directory_path() / "crash_log_XXXXXX").string();
        REQUIRE(::mkdtemp(t.data()) != nullptr);
        path = t;
    }
    ~Dir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};
/// Runs `body` in a child process that logs to `log`; returns its wait status.
template <class F> int in_child(const fs::path& log, F body) {
    const pid_t pid = ::fork();
    if (pid == 0) {
        for (const int s : cl::kSignals) {
            ::signal(s, SIG_DFL); // not the test runner's handlers
        }
        if (!cl::start(log.string(), nullptr)) {
            ::_exit(99);
        }
        body();
        ::_exit(0);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    return status;
}
} // namespace

TEST_CASE("crash log: a bad memory access leaves the last messages and a call stack") {
    const Dir d;
    const fs::path log = d.path / "game.log";
    const int st = in_child(log, [] {
        std::fprintf(stderr, "last words\n");
        volatile std::uintptr_t where = 16;
        *reinterpret_cast<volatile int*>(where) = 1;
    });
    CHECK(WIFSIGNALED(st));
    CHECK(WTERMSIG(st) == SIGSEGV);
    const std::string t = text(log);
    CHECK(t.find("last words") < t.find("=== CRASH: signal 11, address 0x10"));
    CHECK(t.find("  #1 ") != std::string::npos);
    CHECK(fs::exists(d.path / "game.log.failed"));
}

TEST_CASE("crash log: abort is reported and still ends the process") {
    const Dir d;
    const fs::path log = d.path / "game.log";
    const int st = in_child(log, [] { std::abort(); });
    CHECK(WIFSIGNALED(st));
    CHECK(WTERMSIG(st) == SIGABRT);
    CHECK(text(log).find("=== CRASH: signal 6") != std::string::npos);
}

TEST_CASE("crash log: exit codes, the session before, and the size limit") {
    const Dir d;
    const fs::path log = d.path / "game.log", failed = d.path / "game.log.failed";
    CHECK(in_child(log, [] { cl::finish(3); }) == 0);
    CHECK(text(log).find("ended with code 3") != std::string::npos);
    CHECK(fs::exists(failed));
    CHECK(in_child(log, [] { cl::finish(0); }) == 0);
    CHECK_FALSE(fs::exists(failed)); // a clean run clears it
    CHECK(text(d.path / "game.log.old").find("ended with code 3") != std::string::npos);
    CHECK(in_child(log, [] {
              for (int i = 0; i < 30000; ++i) {
                  std::fprintf(stderr, "a line of the log, number %d\n", i);
              }
              cl::finish(0);
          }) == 0);
    CHECK(fs::file_size(log) <= static_cast<std::uintmax_t>(cl::kMaxBytes));
    CHECK(fs::file_size(d.path / "game.log.old") <= static_cast<std::uintmax_t>(cl::kMaxBytes));
    CHECK(text(log).find("number 29999") != std::string::npos);
}
#endif
