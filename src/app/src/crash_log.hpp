#pragma once
// A log file that survives a crash (Android, where nobody sees stderr): stderr goes to the file and
// to an echo function, and a fatal signal appends its call stack. The files are <log>, <log>.old
// (the session before, or the first part of a long one) and, after a failure, <log>.failed.
// The stack holds offsets into the library; tools/symbolizers need the unstripped build of it.
#ifndef _WIN32
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unwind.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

namespace anno::app::crash_log {

inline constexpr int kSignals[] = {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL, SIGTRAP};
inline constexpr long kMaxBytes = 512 * 1024;

struct State {
    int fd = -1;            // stays the same number when the file is replaced
    char failed[512] = {};  // <log>.failed
    struct sigaction before[std::size(kSignals)] = {};
    std::atomic<bool> crashed{false};
};
inline State& state() {
    static State s;
    return s;
}

// From here to on_signal only calls that are safe in a signal handler (dladdr by convention).
inline void put(int fd, const char* s) {
    if (::write(fd, s, std::strlen(s)) < 0) {
        // nothing left to report it to
    }
}
inline void put_number(int fd, std::uintptr_t v, unsigned base) {
    char b[24];
    char* p = b + sizeof b;
    *--p = '\0';
    do {
        *--p = "0123456789abcdef"[v % base];
        v /= base;
    } while (v != 0);
    put(fd, p);
}
inline void mark_failed() {
    const int fd = ::open(state().failed, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        ::close(fd);
    }
}
inline _Unwind_Reason_Code put_frame(_Unwind_Context* c, void* n) {
    const int fd = state().fd;
    auto& depth = *static_cast<int*>(n);
    const auto pc = static_cast<std::uintptr_t>(_Unwind_GetIP(c));
    if (pc == 0 || depth >= 64) {
        return _URC_END_OF_STACK;
    }
    put(fd, "  #");
    put_number(fd, static_cast<std::uintptr_t>(depth++), 10);
    Dl_info at{};
    if (::dladdr(reinterpret_cast<void*>(pc), &at) != 0 && at.dli_fname != nullptr) {
        const char* slash = std::strrchr(at.dli_fname, '/');
        put(fd, " ");
        put(fd, slash != nullptr ? slash + 1 : at.dli_fname);
        put(fd, "+0x");
        put_number(fd, pc - reinterpret_cast<std::uintptr_t>(at.dli_fbase), 16);
        if (at.dli_sname != nullptr) {
            put(fd, " ");
            put(fd, at.dli_sname);
        }
    } else {
        put(fd, " 0x");
        put_number(fd, pc, 16);
    }
    put(fd, "\n");
    return _URC_NO_REASON;
}
inline void on_signal(int sig, siginfo_t* info, void* context) {
    State& s = state();
    struct sigaction before{};
    for (std::size_t i = 0; i < std::size(kSignals); ++i) { // a second fault ends the process
        ::sigaction(kSignals[i], &s.before[i], nullptr);
        if (kSignals[i] == sig) {
            before = s.before[i];
        }
    }
    if (!s.crashed.exchange(true)) {
        ::usleep(50'000); // the last messages are still on their way to the file
        put(s.fd, "=== CRASH: signal ");
        put_number(s.fd, static_cast<std::uintptr_t>(sig), 10);
        if (sig == SIGSEGV || sig == SIGBUS) {
            put(s.fd, ", address 0x");
            put_number(s.fd, reinterpret_cast<std::uintptr_t>(info->si_addr), 16);
        }
        put(s.fd, "\n");
        mark_failed();
        int depth = 0;
        _Unwind_Backtrace(put_frame, &depth);
        ::fsync(s.fd);
    }
    // Then what would have happened without this handler: Android's own crash report, or the end.
    if ((before.sa_flags & SA_SIGINFO) != 0 && before.sa_sigaction != nullptr) {
        before.sa_sigaction(sig, info, context);
    } else if (info->si_code <= 0) {
        ::raise(sig); // sent, not caused by an instruction that would now run again
    }
}

/// Starts logging to `path` and catching crashes. `echo` also gets every line.
inline bool start(const std::string& path, void (*echo)(const char*)) {
    State& s = state();
    std::snprintf(s.failed, sizeof s.failed, "%s.failed", path.c_str());
    ::unlink(s.failed);
    ::rename(path.c_str(), (path + ".old").c_str());
    const auto create = [path] {
        return ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0600);
    };
    s.fd = create();
    int fds[2];
    if (s.fd < 0 || ::pipe(fds) != 0) {
        return false;
    }
    ::dup2(fds[1], STDERR_FILENO);
    ::close(fds[1]);
    std::setvbuf(stderr, nullptr, _IOLBF, 1024);
    std::thread([in_fd = fds[0], path, create, echo] {
        FILE* in = ::fdopen(in_fd, "r");
        char line[1024];
        long bytes = 0;
        while (in != nullptr && std::fgets(line, sizeof line, in) != nullptr) {
            if (echo != nullptr) {
                echo(line);
            }
            const auto n = static_cast<long>(std::strlen(line));
            if (bytes + n > kMaxBytes) {
                ::rename(path.c_str(), (path + ".old").c_str());
                if (const int next = create(); next >= 0) {
                    ::dup2(next, state().fd);
                    ::close(next);
                }
                bytes = 0;
            }
            bytes += n;
            put(state().fd, line);
        }
    }).detach();
    struct sigaction act{};
    act.sa_sigaction = on_signal;
    act.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&act.sa_mask);
    for (std::size_t i = 0; i < std::size(kSignals); ++i) {
        ::sigaction(kSignals[i], &act, &s.before[i]);
    }
    return true;
}

/// The program ends by itself; any code but 0 counts as a failure.
inline void finish(int code) {
    std::fprintf(stderr, "open1503: ended with code %d\n", code);
    if (code != 0) {
        mark_failed();
    }
    ::usleep(50'000); // let the last messages reach the file
}

} // namespace anno::app::crash_log
#endif
