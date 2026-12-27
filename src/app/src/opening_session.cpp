#include <cstdio>
#include <fstream>
#include <system_error>

#include <anno/app/cli.hpp>
#include <anno/app/opening_session.hpp>

namespace anno::app {

OpeningSaver::OpeningSaver(PlayRunner& runner, OpeningIdentity identity, std::filesystem::path dir)
    : runner_(runner), identity_(std::move(identity)), dir_(std::move(dir)),
      state_(std::make_shared<SharedState>()) {
    target_ = dir_ / ("quicksave-seat" + std::to_string(identity_.seat) + ".sav");
    worker_ = std::thread([this] { work(); });
}

OpeningSaver::~OpeningSaver() {
    // A capture asked for and not taken yet holds state_: cancel queued captures, mark stop under
    // SharedState (so an in-flight capture completing on the sim thread after teardown safely drops
    // its result without touching destroyed OpeningSaver memory), then join the writer thread.
    runner_.cancel_capture();
    {
        const std::lock_guard lock(state_->mu);
        state_->stop = true;
    }
    state_->cv.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

std::string OpeningSaver::request() {
    {
        const std::lock_guard lock(state_->mu);
        if (state_->pending) {
            return "a save is already pending";
        }
        state_->pending = true;
    }
    const bool asked = runner_.request_capture([st = state_](WorldCapture c) {
        {
            const std::lock_guard lock(st->mu);
            if (st->stop) {
                return;
            }
            st->jobs.push_back(std::move(c));
        }
        st->cv.notify_one();
    });
    if (!asked) {
        const std::lock_guard lock(state_->mu);
        state_->pending = false;
        return "a capture is already pending";
    }
    return "saving at the next turn (result follows)";
}

std::string OpeningSaver::status() const {
    const std::lock_guard lock(state_->mu);
    return state_->status;
}

std::string OpeningSaver::write_file(const std::filesystem::path& path,
                                     const std::vector<std::uint8_t>& bytes) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return "cannot create " + to_utf8(path.parent_path()) + ": " + ec.message();
        }
    }
    std::filesystem::path tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return "cannot write " + to_utf8(tmp);
        }
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out) {
            std::filesystem::remove(tmp, ec);
            return "write to " + to_utf8(tmp) + " failed (disk full?)";
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::error_code ignore;
        std::filesystem::remove(tmp, ignore);
        return "cannot replace " + to_utf8(path) + ": " + ec.message();
    }
    return {};
}

void OpeningSaver::work() {
    for (;;) {
        WorldCapture capture;
        {
            std::unique_lock lock(state_->mu);
            state_->cv.wait(lock, [this] { return state_->stop || !state_->jobs.empty(); });
            if (state_->jobs.empty()) {
                return; // stopping, nothing left to write
            }
            capture = std::move(state_->jobs.front());
            state_->jobs.pop_front();
        }
        OpeningSave save;
        save.identity = identity_;
        save.turn = capture.turn;
        save.tick = capture.tick;
        save.state_hash = capture.hash;
        save.world = std::move(capture.save);
        const std::vector<std::uint8_t> bytes = format_opening_save(save);
        // What was formatted must read back as what was saved: a file that cannot be resumed is a
        // failed save, not "saved".
        std::string error;
        if (const auto back = parse_opening_save(bytes); !back.ok()) {
            error = "the save does not read back: " + back.error();
        } else if (back.value().state_hash != save.state_hash || back.value().world != save.world) {
            error = "the save does not read back as written";
        } else {
            error = write_file(target_, bytes);
        }
        char hash[32];
        std::snprintf(hash, sizeof hash, "%016llx", static_cast<unsigned long long>(capture.hash));
        std::string line = error.empty() ? "saved " + to_utf8(target_) + " (turn " +
                                               std::to_string(save.turn) + ", tick " +
                                               std::to_string(save.tick) + ", hash " + hash + ")"
                                         : "SAVE FAILED: " + error + " (the session continues)";
        const std::lock_guard lock(state_->mu);
        state_->status = std::move(line);
        state_->pending = false;
    }
}

} // namespace anno::app
