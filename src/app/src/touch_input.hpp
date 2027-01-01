#pragma once
// Touch gestures as the mouse events the game already understands (Android).
//   tap                     left click
//   one-finger drag         pans the map; over the interface or with a tool armed: left drag
//   long press              right click (order, cancel); on the interface it only moves the
//                           pointer there, which shows the explanation a mouse gets by hovering
//   two fingers             pinch zooms; moving both pans
// While a building is being placed, a tap puts its preview there and a finger on the preview takes
// it along (hover) without a jump; confirm() then clicks there.
// Coordinates are window coordinates. No SDL window is needed, so this is unit-tested.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace anno::app {

class TouchInput {
public:
    static constexpr std::uint64_t kLongPressMs = 450;
    static constexpr std::uint64_t kDoubleTapMs = 300;

    enum class Drag { Left, Pan, Hover };
    /// What a one-finger drag starting here does: the left button (interface, road tool), panning
    /// the map, or moving a building preview.
    std::function<Drag(float, float)> drag_at = [](float, float) { return Drag::Left; };
    /// True where a tap only moves a building preview instead of clicking.
    std::function<bool(float, float)> tap_hovers = [](float, float) { return false; };
    /// True where a long press explains instead of clicking right.
    std::function<bool(float, float)> explains_at = [](float, float) { return false; };
    /// Called when a long press takes effect (or, true, picks up the building preview).
    std::function<void(bool)> on_long_press = [](bool) {};
    /// Movement, in window units, below which a touch is still a tap.
    float slop = 16.0f;

    /// Takes a finger event; returns false for every other event.
    bool handle(const SDL_Event& ev, float win_w, float win_h, std::uint64_t now_ms) {
        const float x = ev.tfinger.x * win_w;
        const float y = ev.tfinger.y * win_h;
        switch (ev.type) {
        case SDL_EVENT_FINGER_DOWN: down(ev.tfinger.fingerID, x, y, now_ms); return true;
        case SDL_EVENT_FINGER_MOTION: move(ev.tfinger.fingerID, x, y); return true;
        case SDL_EVENT_FINGER_UP: up(ev.tfinger.fingerID, now_ms); return true;
        case SDL_EVENT_FINGER_CANCELED: cancel(); return true;
        default: return false;
        }
    }

    /// Call once per frame, before polling: releases events held for this frame.
    void begin_frame(std::uint64_t now_ms) {
        blocked_ = false;
        if (mode_ == Mode::Pending && now_ms - down_ms_ >= kLongPressMs) {
            if (drag_at(start_x_, start_y_) == Drag::Hover) {
                grab();
                on_long_press(true);
                return;
            }
            if (tap_hovers(start_x_, start_y_)) {
                return; // a finger at rest does not put the building away
            }
            if (explains_at(start_x_, start_y_)) {
                motion(start_x_, start_y_);
                mode_ = Mode::Explain;
                on_long_press(false);
                return;
            }
            press(SDL_BUTTON_RIGHT, start_x_, start_y_);
            release(SDL_BUTTON_RIGHT, start_x_, start_y_);
            mode_ = Mode::Done;
            on_long_press(false);
        }
    }

    /// Next translated event. A button's press and release never share a frame: the game samples
    /// button state once per frame.
    std::optional<SDL_Event> next() {
        if (blocked_ || out_.empty()) {
            return std::nullopt;
        }
        SDL_Event e = out_.front();
        out_.pop_front();
        blocked_ = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP;
        return e;
    }

    /// Moves the pointer without a button.
    void hover(float x, float y) {
        hover_ = {x, y};
        motion(x, y);
    }
    /// Where the building preview was last put.
    [[nodiscard]] const std::optional<std::pair<float, float>>& hovered() const { return hover_; }
    void forget_hover() { hover_.reset(); }
    /// Clicks at the building preview.
    void confirm() {
        if (hover_) {
            press(SDL_BUTTON_LEFT, hover_->first, hover_->second);
            release(SDL_BUTTON_LEFT, hover_->first, hover_->second);
        }
    }
    /// No finger is down and nothing waits to be delivered.
    [[nodiscard]] bool idle() const { return fingers_.empty() && out_.empty(); }

    [[nodiscard]] bool finger_down() const { return !fingers_.empty(); }
    /// A finger is moving the map, a preview or a mark.
    [[nodiscard]] bool moving() const {
        return mode_ == Mode::Left || mode_ == Mode::Pan || mode_ == Mode::Hover ||
               mode_ == Mode::Pinch;
    }
    /// A long press on the interface is being held.
    [[nodiscard]] bool explaining() const { return mode_ == Mode::Explain; }

    /// Whether a pinch has ended since the last call (its last wheel steps are delivered first).
    [[nodiscard]] bool take_pinch_end() { return out_.empty() && std::exchange(pinched_, false); }

    /// Ends every gesture and releases a held button (interruption, focus loss).
    void cancel() {
        end_hold();
        fingers_.clear();
        mode_ = Mode::Idle;
    }

private:
    enum class Mode { Idle, Pending, Left, Pan, Hover, Explain, Pinch, Done };
    struct Finger {
        SDL_FingerID id;
        float x, y;
    };

    void down(SDL_FingerID id, float x, float y, std::uint64_t now) {
        fingers_.push_back({id, x, y});
        if (fingers_.size() == 1) {
            mode_ = Mode::Pending;
            down_ms_ = now;
            start_x_ = x;
            start_y_ = y;
            if (!tap_hovers(x, y)) {
                motion(x, y); // the game learns what lies under the finger before it acts
            }
        } else if (fingers_.size() == 2) {
            end_hold();
            mode_ = Mode::Pinch;
            std::tie(start_x_, start_y_) = centre();
            dist_ = distance();
        }
    }

    void move(SDL_FingerID id, float x, float y) {
        const auto f = std::find_if(fingers_.begin(), fingers_.end(),
                                    [id](const Finger& o) { return o.id == id; });
        if (f == fingers_.end()) {
            return;
        }
        f->x = x;
        f->y = y;
        if (mode_ == Mode::Pending && std::hypot(x - start_x_, y - start_y_) > slop) {
            const Drag drag = drag_at(start_x_, start_y_);
            if (drag == Drag::Hover) {
                grab();
            } else {
                mode_ = drag == Drag::Left ? Mode::Left : Mode::Pan;
                held_ = drag == Drag::Left ? SDL_BUTTON_LEFT : SDL_BUTTON_RIGHT;
                press(held_, start_x_, start_y_);
            }
        }
        if (mode_ == Mode::Hover) {
            hover(std::max(0.0f, x + grab_x_), std::max(0.0f, y + grab_y_));
        }
        if (mode_ == Mode::Left || mode_ == Mode::Pan || mode_ == Mode::Explain) {
            motion(x, y);
        } else if (mode_ == Mode::Pinch && fingers_.size() >= 2) {
            const auto [cx, cy] = centre();
            // The right button pans, but pressed and released in place it is an order: hold it
            // only once the fingers have really travelled together.
            if (held_ == 0 && std::hypot(cx - start_x_, cy - start_y_) > slop) {
                press(SDL_BUTTON_RIGHT, start_x_, start_y_);
                held_ = SDL_BUTTON_RIGHT;
            }
            motion(cx, cy);
            const float d = distance();
            if (dist_ > 1.0f && d > 1.0f) {
                // The game scales by 1.18^wheel for wheel steps below 0.5.
                const float steps = std::log(d / dist_) / std::log(1.18f);
                if (std::abs(steps) > 0.03f) {
                    wheel(std::clamp(steps, -0.49f, 0.49f));
                    dist_ = d;
                }
            }
        }
    }

    void up(SDL_FingerID id, std::uint64_t now) {
        const auto f = std::find_if(fingers_.begin(), fingers_.end(),
                                    [id](const Finger& o) { return o.id == id; });
        if (f == fingers_.end()) {
            return;
        }
        fingers_.erase(f);
        pinched_ = pinched_ || mode_ == Mode::Pinch;
        if (mode_ == Mode::Pending && tap_hovers(start_x_, start_y_)) {
            hover(start_x_, start_y_);
        } else if (mode_ == Mode::Pending) {
            const bool twice = now - tap_ms_ <= kDoubleTapMs &&
                               std::hypot(start_x_ - tap_x_, start_y_ - tap_y_) <= 2.0f * slop;
            press(SDL_BUTTON_LEFT, start_x_, start_y_, twice ? 2 : 1);
            release(SDL_BUTTON_LEFT, start_x_, start_y_);
            tap_ms_ = twice ? 0 : now;
            tap_x_ = start_x_;
            tap_y_ = start_y_;
        } else {
            end_hold();
        }
        mode_ = fingers_.empty() ? Mode::Idle : Mode::Done;
    }

    void grab() {
        mode_ = Mode::Hover;
        grab_x_ = hover_ ? hover_->first - start_x_ : 0.0f;
        grab_y_ = hover_ ? hover_->second - start_y_ : 0.0f;
    }
    void end_hold() {
        if (held_ != 0) {
            release(held_, last_x_, last_y_);
            held_ = 0;
        }
    }
    std::pair<float, float> centre() const {
        return {(fingers_[0].x + fingers_[1].x) * 0.5f, (fingers_[0].y + fingers_[1].y) * 0.5f};
    }
    float distance() const {
        return std::hypot(fingers_[0].x - fingers_[1].x, fingers_[0].y - fingers_[1].y);
    }
    void motion(float x, float y) {
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.x = last_x_ = x;
        e.motion.y = last_y_ = y;
        out_.push_back(e);
    }
    void press(Uint8 button, float x, float y, Uint8 clicks = 1) {
        motion(x, y);
        push_button(SDL_EVENT_MOUSE_BUTTON_DOWN, button, x, y, clicks);
    }
    void release(Uint8 button, float x, float y) {
        push_button(SDL_EVENT_MOUSE_BUTTON_UP, button, x, y, 1);
    }
    void push_button(Uint32 type, Uint8 button, float x, float y, Uint8 clicks) {
        SDL_Event e{};
        e.type = type;
        e.button.button = button;
        e.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.clicks = clicks;
        e.button.x = x;
        e.button.y = y;
        out_.push_back(e);
    }
    void wheel(float steps) {
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_WHEEL;
        e.wheel.y = steps;
        out_.push_back(e);
    }

    std::vector<Finger> fingers_;
    std::deque<SDL_Event> out_;
    std::optional<std::pair<float, float>> hover_;
    Mode mode_ = Mode::Idle;
    Uint8 held_ = 0;
    bool blocked_ = false;
    bool pinched_ = false;
    std::uint64_t down_ms_ = 0, tap_ms_ = 0;
    float grab_x_ = 0, grab_y_ = 0; ///< from the finger to the preview it holds
    float start_x_ = 0, start_y_ = 0, last_x_ = 0, last_y_ = 0, tap_x_ = 0, tap_y_ = 0, dist_ = 0;
};

} // namespace anno::app
