#include "anno/app/sim_pool.hpp"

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

void SimPool::drain(std::unique_lock<std::mutex>& lock) const {
    while (next_ < n_) {
        const std::uint64_t i = next_++;
        ++running_;
        const Body body = body_;
        void* ctx = ctx_;
        lock.unlock();
        body(ctx, i);
        lock.lock();
        --running_;
    }
    if (running_ == 0) {
        done_.notify_all();
    }
}

void SimPool::run(std::uint64_t n, Body body, void* ctx) const {
    if (threads_.empty() || n < 2 || s_in_sim_pool) {
        for (std::uint64_t i = 0; i < n; ++i) {
            body(ctx, i);
        }
        return;
    }
    const SimPoolScope scope;
    std::unique_lock lock(mutex_);
    n_ = n;
    next_ = 0;
    body_ = body;
    ctx_ = ctx;
    ++batch_;
    wake_.notify_all();
    drain(lock);
    done_.wait(lock, [this] { return next_ >= n_ && running_ == 0; });
    n_ = next_ = 0;
}

void SimPool::work() {
    const SimPoolScope scope;
    std::unique_lock lock(mutex_);
    std::uint64_t seen = 0;
    for (;;) {
        wake_.wait(lock, [&] { return stop_ || (batch_ != seen && next_ < n_); });
        if (stop_) {
            return;
        }
        seen = batch_;
        drain(lock);
    }
}

} // namespace anno::app
