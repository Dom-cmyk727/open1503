#include "anno/app/sim_pool.hpp"

#include <utility>

namespace anno::app {

namespace {
thread_local bool s_in_sim_pool = false;

struct SimPoolScope {
    bool prev;
    SimPoolScope() : prev(s_in_sim_pool) { s_in_sim_pool = true; }
    ~SimPoolScope() { s_in_sim_pool = prev; }
};
} // namespace

SimPool::SimPool(std::size_t threads) {
    for (std::size_t i = 0; i < threads; ++i) {
        threads_.emplace_back([this] { work(); });
    }
}

SimPool::~SimPool() {
    {
        const std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    for (auto& t : threads_) {
        t.join();
    }
}

void SimPool::drain(std::uint64_t n, Body body, void* ctx) const {
    for (;;) {
        const std::uint64_t i = next_.fetch_add(1, std::memory_order_relaxed);
        if (i >= n) {
            break;
        }
        try {
            body(ctx, i);
        } catch (...) {
            const std::lock_guard lock(mutex_);
            if (!err_) {
                err_ = std::current_exception();
            }
            next_.store(n, std::memory_order_relaxed);
            break;
        }
    }
}

void SimPool::run(std::uint64_t n, Body body, void* ctx) const {
    if (threads_.empty() || n < 2 || s_in_sim_pool) {
        for (std::uint64_t i = 0; i < n; ++i) {
            body(ctx, i);
        }
        return;
    }
    const std::lock_guard caller_lock(caller_mutex_);
    const SimPoolScope scope;
    {
        const std::lock_guard lock(mutex_);
        n_ = n;
        next_.store(0, std::memory_order_relaxed);
        body_ = body;
        ctx_ = ctx;
        err_ = nullptr;
        running_ = threads_.size();
        ++batch_;
    }
    wake_.notify_all();
    drain(n, body, ctx);
    std::exception_ptr rethrow;
    {
        std::unique_lock lock(mutex_);
        done_.wait(lock, [this] { return running_ == 0; });
        n_ = 0;
        next_.store(0, std::memory_order_relaxed);
        rethrow = std::exchange(err_, nullptr);
    }
    if (rethrow) {
        std::rethrow_exception(rethrow);
    }
}

void SimPool::work() {
    const SimPoolScope scope;
    std::unique_lock lock(mutex_);
    std::uint64_t seen = 0;
    for (;;) {
        wake_.wait(lock, [&] { return stop_ || batch_ != seen; });
        if (stop_) {
            return;
        }
        seen = batch_;
        const std::uint64_t n = n_;
        const Body body = body_;
        void* ctx = ctx_;
        lock.unlock();
        drain(n, body, ctx);
        lock.lock();
        if (--running_ == 0) {
            done_.notify_all();
        }
    }
}

} // namespace anno::app
