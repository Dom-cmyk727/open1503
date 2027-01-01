#include <doctest/doctest.h>

#include "anno/app/zoom.hpp"
#include "../src/touch_input.hpp"
#include "../src/touch_tools.hpp"

#include <vector>

using anno::app::TouchInput;

namespace {
SDL_Event finger(Uint32 type, SDL_FingerID id, float x, float y) {
    SDL_Event e{};
    e.type = type;
    e.tfinger.fingerID = id;
    e.tfinger.x = x / 1000.0f;
    e.tfinger.y = y / 1000.0f;
    return e;
}
void send(TouchInput& t, Uint32 type, SDL_FingerID id, float x, float y, std::uint64_t ms) {
    CHECK(t.handle(finger(type, id, x, y), 1000.0f, 1000.0f, ms));
}
std::vector<SDL_Event> frame(TouchInput& t, std::uint64_t ms) {
    t.begin_frame(ms);
    std::vector<SDL_Event> out;
    while (auto e = t.next()) {
        out.push_back(*e);
    }
    return out;
}
int count(const std::vector<SDL_Event>& v, Uint32 type, int button = 0) {
    int n = 0;
    for (const auto& e : v) {
        n += e.type == type && (button == 0 || e.button.button == button) ? 1 : 0;
    }
    return n;
}
} // namespace

TEST_CASE("a tap presses and releases left in separate frames") {
    TouchInput t;
    send(t, SDL_EVENT_FINGER_DOWN, 1, 100, 100, 1000);
    send(t, SDL_EVENT_FINGER_UP, 1, 100, 100, 1050);
    const auto a = frame(t, 1060);
    CHECK(count(a, SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_LEFT) == 1);
    CHECK(count(a, SDL_EVENT_MOUSE_BUTTON_UP) == 0);
    CHECK(count(frame(t, 1076), SDL_EVENT_MOUSE_BUTTON_UP, SDL_BUTTON_LEFT) == 1);
    CHECK(frame(t, 2000).empty());
}

TEST_CASE("a one-finger drag pans the map and left-drags the interface") {
    for (const bool ui : {false, true}) {
        TouchInput t;
        t.drag_at = [ui](float, float) { return ui ? TouchInput::Drag::Left : TouchInput::Drag::Pan; };
        const int button = ui ? SDL_BUTTON_LEFT : SDL_BUTTON_RIGHT;
        send(t, SDL_EVENT_FINGER_DOWN, 1, 100, 100, 1000);
        send(t, SDL_EVENT_FINGER_MOTION, 1, 105, 100, 1010); // still a tap
        CHECK(count(frame(t, 1016), SDL_EVENT_MOUSE_BUTTON_DOWN) == 0);
        send(t, SDL_EVENT_FINGER_MOTION, 1, 200, 100, 1030);
        const auto press = frame(t, 1032);
        REQUIRE(count(press, SDL_EVENT_MOUSE_BUTTON_DOWN, button) == 1);
        CHECK(press.back().button.x == doctest::Approx(100)); // starts where the finger did
        const auto drag = frame(t, 1048);
        REQUIRE(count(drag, SDL_EVENT_MOUSE_MOTION) == 1);
        CHECK(drag.front().motion.x == doctest::Approx(200));
        send(t, SDL_EVENT_FINGER_UP, 1, 200, 100, 1060);
        CHECK(count(frame(t, 1064), SDL_EVENT_MOUSE_BUTTON_UP, button) == 1);
    }
}

TEST_CASE("a long press is one right click and no left click") {
    TouchInput t;
    send(t, SDL_EVENT_FINGER_DOWN, 1, 100, 100, 1000);
    CHECK(count(frame(t, 1200), SDL_EVENT_MOUSE_BUTTON_DOWN) == 0);
    CHECK(count(frame(t, 1450), SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_RIGHT) == 1);
    CHECK(count(frame(t, 1466), SDL_EVENT_MOUSE_BUTTON_UP, SDL_BUTTON_RIGHT) == 1);
    send(t, SDL_EVENT_FINGER_UP, 1, 100, 100, 1500);
    CHECK(frame(t, 1510).empty());
}

TEST_CASE("a pinch zooms and leaves no button held") {
    TouchInput t;
    send(t, SDL_EVENT_FINGER_DOWN, 1, 400, 500, 1000);
    send(t, SDL_EVENT_FINGER_DOWN, 2, 600, 500, 1010);
    (void)frame(t, 1016);
    for (int i = 1; i <= 10; ++i) {
        send(t, SDL_EVENT_FINGER_MOTION, 2, 600.0f + 10.0f * static_cast<float>(i), 500, 1016);
    }
    float wheel = 0;
    for (const std::uint64_t ms : {1032u, 1033u}) { // the pan's button press ends the first frame
        for (const auto& e : frame(t, ms)) {
            wheel += e.type == SDL_EVENT_MOUSE_WHEEL ? e.wheel.y : 0.0f;
        }
    }
    CHECK(std::pow(1.18f, wheel) == doctest::Approx(1.5f).epsilon(0.02));
    send(t, SDL_EVENT_FINGER_UP, 1, 400, 500, 1040);
    send(t, SDL_EVENT_FINGER_UP, 2, 700, 500, 1041);
    CHECK_FALSE(t.take_pinch_end()); // events of the pinch still wait
    CHECK(count(frame(t, 1048), SDL_EVENT_MOUSE_BUTTON_UP, SDL_BUTTON_RIGHT) == 1);
    CHECK(frame(t, 1064).empty());
    CHECK(t.take_pinch_end());
    CHECK_FALSE(t.take_pinch_end()); // once
}

TEST_CASE("a pinch that ends close to an exact zoom level comes to rest on it") {
    const auto& levels = anno::render::ZoomLevels::original();
    const double native = levels.tile_w(0);
    CHECK(anno::app::zoom_snap(native * 1.03, levels) == native);
    CHECK(anno::app::zoom_snap(native * 0.96, levels) == native);
    CHECK(anno::app::zoom_snap(native * 1.97, levels) == native * 2.0);
    CHECK(anno::app::zoom_snap(levels.tile_w(1) * 1.04, levels) == levels.tile_w(1));
    CHECK(anno::app::zoom_snap(native * 1.2, levels) == native * 1.2);
    CHECK(anno::app::zoom_snap(native * 0.75, levels) == native * 0.75);
}

TEST_CASE("a centred pinch never presses a button, so it gives no order") {
    TouchInput t;
    send(t, SDL_EVENT_FINGER_DOWN, 1, 400, 500, 1000);
    send(t, SDL_EVENT_FINGER_DOWN, 2, 600, 500, 1010);
    int buttons = 0, wheels = 0;
    std::uint64_t ms = 1016;
    for (int i = 1; i <= 10; ++i, ms += 16) {
        const float d = 8.0f * static_cast<float>(i);
        send(t, SDL_EVENT_FINGER_MOTION, 1, 400.0f - d, 500, ms);
        send(t, SDL_EVENT_FINGER_MOTION, 2, 600.0f + d, 500, ms);
        const auto f = frame(t, ms);
        buttons += count(f, SDL_EVENT_MOUSE_BUTTON_DOWN);
        wheels += count(f, SDL_EVENT_MOUSE_WHEEL);
    }
    send(t, SDL_EVENT_FINGER_UP, 1, 320, 500, ms);
    send(t, SDL_EVENT_FINGER_UP, 2, 680, 500, ms);
    buttons += count(frame(t, ms + 16), SDL_EVENT_MOUSE_BUTTON_DOWN);
    CHECK(buttons == 0);
    CHECK(wheels > 0);
}

TEST_CASE("placing: taps and drags move the preview, confirm clicks there") {
    TouchInput t;
    t.tap_hovers = [](float, float) { return true; };
    t.drag_at = [](float, float) { return TouchInput::Drag::Hover; };
    t.confirm(); // nothing placed yet
    CHECK(frame(t, 990).empty());
    send(t, SDL_EVENT_FINGER_DOWN, 1, 300, 300, 1000);
    send(t, SDL_EVENT_FINGER_UP, 1, 300, 300, 1040);
    send(t, SDL_EVENT_FINGER_DOWN, 1, 300, 300, 1100);
    send(t, SDL_EVENT_FINGER_MOTION, 1, 420, 350, 1120);
    send(t, SDL_EVENT_FINGER_UP, 1, 420, 350, 1140);
    CHECK(count(frame(t, 1150), SDL_EVENT_MOUSE_BUTTON_DOWN) == 0);
    CHECK(t.idle());
    t.confirm();
    const auto f = frame(t, 1166);
    REQUIRE(count(f, SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_LEFT) == 1);
    CHECK(f.back().button.x == doctest::Approx(420));
    CHECK(count(frame(t, 1182), SDL_EVENT_MOUSE_BUTTON_UP, SDL_BUTTON_LEFT) == 1);
}

TEST_CASE("two quick taps are a double click, and a cancelled drag releases") {
    TouchInput t;
    int clicks = 0;
    for (const std::uint64_t ms : {1000u, 1200u}) {
        send(t, SDL_EVENT_FINGER_DOWN, 1, 100, 100, ms);
        send(t, SDL_EVENT_FINGER_UP, 1, 100, 100, ms + 40);
        for (const auto& e : frame(t, ms + 50)) {
            clicks = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? e.button.clicks : clicks;
        }
        (void)frame(t, ms + 66);
    }
    CHECK(clicks == 2);
    send(t, SDL_EVENT_FINGER_DOWN, 1, 100, 100, 3000);
    send(t, SDL_EVENT_FINGER_MOTION, 1, 300, 100, 3010);
    t.cancel();
    int up = 0;
    for (std::uint64_t ms = 3020; ms < 3100; ms += 16) {
        up += count(frame(t, ms), SDL_EVENT_MOUSE_BUTTON_UP);
    }
    CHECK(up == 1);
}

TEST_CASE("a finger takes the preview along without a jump, also after resting on it") {
    TouchInput t;
    t.tap_hovers = [](float, float) { return true; };
    t.drag_at = [&](float x, float y) {
        const auto& h = t.hovered();
        return h && std::hypot(x - h->first, y - h->second) < 60.0f ? TouchInput::Drag::Hover
                                                                    : TouchInput::Drag::Pan;
    };
    send(t, SDL_EVENT_FINGER_DOWN, 1, 300, 400, 1000);
    send(t, SDL_EVENT_FINGER_UP, 1, 300, 400, 1050);
    (void)frame(t, 1060);
    send(t, SDL_EVENT_FINGER_DOWN, 1, 320, 430, 2000);
    send(t, SDL_EVENT_FINGER_MOTION, 1, 370, 530, 2010);
    send(t, SDL_EVENT_FINGER_UP, 1, 370, 530, 2020);
    CHECK(count(frame(t, 2030), SDL_EVENT_MOUSE_BUTTON_DOWN) == 0);
    REQUIRE(t.hovered());
    CHECK(t.hovered()->first == doctest::Approx(350));
    CHECK(t.hovered()->second == doctest::Approx(500));
    send(t, SDL_EVENT_FINGER_DOWN, 1, 340, 500, 3000);
    CHECK(count(frame(t, 3600), SDL_EVENT_MOUSE_BUTTON_DOWN) == 0); // no right click
    CHECK(t.moving());
    send(t, SDL_EVENT_FINGER_MOTION, 1, 345, 500, 3610);
    CHECK(t.hovered()->first == doctest::Approx(355));
    send(t, SDL_EVENT_FINGER_MOTION, 1, 5, 500, 3620);
    send(t, SDL_EVENT_FINGER_MOTION, 1, 340, 2, 3630);
    CHECK(t.hovered()->second == doctest::Approx(2));
    send(t, SDL_EVENT_FINGER_UP, 1, 340, 2, 3640);
    (void)frame(t, 3650);
    // Away from it: at rest nothing happens, a drag moves the map.
    send(t, SDL_EVENT_FINGER_DOWN, 1, 800, 800, 4000);
    CHECK(count(frame(t, 4600), SDL_EVENT_MOUSE_BUTTON_DOWN) == 0);
    send(t, SDL_EVENT_FINGER_MOTION, 1, 850, 800, 4610);
    CHECK(count(frame(t, 4620), SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_RIGHT) == 1);
    CHECK(t.hovered()->first == doctest::Approx(350));
}

TEST_CASE("a long press on the interface explains: the pointer moves there and nothing is clicked") {
    TouchInput t;
    t.explains_at = [](float x, float) { return x > 800; };
    send(t, SDL_EVENT_FINGER_DOWN, 1, 900, 100, 1000);
    auto all = frame(t, 1010);
    CHECK(count(all, SDL_EVENT_MOUSE_MOTION) == 1);
    for (const auto& e : frame(t, 1450)) {
        all.push_back(e);
    }
    send(t, SDL_EVENT_FINGER_MOTION, 1, 900, 200, 1500); // on to the next icon
    for (const auto& e : frame(t, 1510)) {
        all.push_back(e);
    }
    CHECK(all.back().motion.y == doctest::Approx(200));
    send(t, SDL_EVENT_FINGER_UP, 1, 900, 200, 1600);
    for (const auto& e : frame(t, 1610)) {
        all.push_back(e);
    }
    CHECK(count(all, SDL_EVENT_MOUSE_BUTTON_DOWN) == 0);
    CHECK(count(all, SDL_EVENT_MOUSE_BUTTON_UP) == 0);
    send(t, SDL_EVENT_FINGER_DOWN, 1, 300, 100, 3000); // on the map it stays an order
    CHECK(count(frame(t, 3450), SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_BUTTON_RIGHT) == 1);
}

TEST_CASE("the buttons of a building stand below it, beside it at the edge, and never on it") {
    using anno::app::TouchTool;
    using anno::ui::Rect;
    const std::vector<TouchTool> tools{TouchTool::Cancel, TouchTool::Rotate, TouchTool::Accept};
    const Rect map{60, 40, 740, 460};
    const auto at = [&](std::optional<Rect> target) {
        return anno::app::place_touch_tools(tools, target, map, 48, 8);
    };
    const auto below = at(Rect{300, 200, 100, 60});
    REQUIRE(below.size() == 3);
    CHECK(below[0].rect.y == 268);
    CHECK(below[0].rect.x == 270);
    CHECK(below[2].rect.right() == 430);
    CHECK(below[2].tool == TouchTool::Accept);
    CHECK(at(Rect{300, 420, 100, 60})[0].rect.x == 408);       // no room below: at its right
    CHECK(at(Rect{690, 420, 100, 60})[2].rect.right() == 682); // nor there: at its left
    CHECK(at(std::nullopt)[2].rect.right() == map.right());
    CHECK(at(std::nullopt)[0].rect.bottom() == map.bottom());
    for (int x = 0; x < 800; x += 7) {
        for (int y = 0; y < 560; y += 7) {
            const Rect target{x, y, 100, 60};
            for (const auto& b : at(target)) {
                const Rect& r = b.rect;
                CHECK((r.x >= map.x && r.y >= map.y && r.right() <= map.right() &&
                       r.bottom() <= map.bottom()));
                CHECK((r.x >= target.right() || r.right() <= target.x || r.y >= target.bottom() ||
                       r.bottom() <= target.y));
            }
        }
    }
    CHECK(anno::app::touch_tool_at(below, 8, 272, 266) == TouchTool::Cancel); // just above it
    CHECK_FALSE(anno::app::touch_tool_at(below, 8, 272, 250).has_value());
}

TEST_CASE("a long press reports itself once, a tap and a drag do not") {
    TouchInput t;
    int presses = 0;
    t.on_long_press = [&](bool) { ++presses; };
    send(t, SDL_EVENT_FINGER_DOWN, 1, 100, 100, 1000);
    frame(t, 1100);
    send(t, SDL_EVENT_FINGER_UP, 1, 100, 100, 1110);
    CHECK(presses == 0);
    send(t, SDL_EVENT_FINGER_DOWN, 1, 100, 100, 2000);
    send(t, SDL_EVENT_FINGER_MOTION, 1, 300, 100, 2050);
    frame(t, 2600);
    send(t, SDL_EVENT_FINGER_UP, 1, 300, 100, 2610);
    CHECK(presses == 0);
    send(t, SDL_EVENT_FINGER_DOWN, 1, 100, 100, 3000);
    frame(t, 3460);
    frame(t, 3480);
    CHECK(presses == 1);
}
