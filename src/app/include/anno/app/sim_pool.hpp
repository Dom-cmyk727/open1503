// A small thread pool lent to the simulation as its sim::Executor (sim::HostHooks): the AI
// pass's placement scans run on it. The calling thread takes jobs too; run() returns after the last.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include <anno/sim/executor.hpp>

namespace anno::app {

class SimPool final : public sim::Executor {
  public:
    /// `threads` helpers besides the caller (0: run() is serial on the caller).
    explicit SimPool(std::size_t threads);
    ~SimPool();
    SimPool(const SimPool&) = delete;
    SimPool& operator=(const SimPool&) = delete;

    void run(std::uint64_t n, Body body, void* ctx) const override;

  private:
    void work();
    /// Takes and runs jobs of the current batch until none is left (lock held on entry/exit).
    void drain(std::unique_lock<std::mutex>& lock) const;

    mutable std::mutex mutex_;
    mutable std::condition_variable wake_, done_;
    mutable std::uint64_t n_ = 0, next_ = 0, running_ = 0, batch_ = 0;
    mutable Body body_ = nullptr;
    mutable void* ctx_ = nullptr;
    bool stop_ = false;
    std::vector<std::thread> threads_;
};

} // namespace anno::app
