// OBJECTPOS sub-records (anno::formats::objectpos): synthetic cases everywhere, the Anlagen.dat
// corpus with ANNO1503_GAME_DIR. Spec: docs/formats/anlagen.md "OBJECTPOS".
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include <anno/formats/anlagen.hpp>
#include <anno/formats/game_source.hpp>
#include <anno/formats/objectpos.hpp>
#include <anno/test/game_dir.hpp>

namespace op = anno::formats::objectpos;

TEST_CASE("objectpos: sub-records, CONPO2 arrows and the round trip") {
    // FIRE with 4 bytes, CONPO2 with two arrows (the second with side 215, kept), CONPOS kept raw.
    const std::vector<std::uint8_t> rec = {'F', 'I', 'R', 'E', 0,   0,   4,   0,   1, 2, 3, 4,
                                           'C', 'O', 'N', 'P', 'O', '2', 6,   0,   0, 2, 1, 4,
                                           4,   215, 'C', 'O', 'N', 'P', 'O', 'S', 2, 0, 0, 4};
    const auto parsed = op::ObjectPos::parse(rec);
    REQUIRE(parsed.ok());
    const auto& o = parsed.value();
    REQUIRE(o.records.size() == 3);
    CHECK(o.records[0].name_str() == "FIRE");
    CHECK(o.records[0].data == std::vector<std::uint8_t>{1, 2, 3, 4});
    CHECK(o.records[2].name_str() == "CONPOS");
    CHECK(o.conpo2() == std::vector<op::Arrow>{{0, 2, 1}, {4, 4, 215}});
    CHECK(o.to_bytes() == rec);
    // No CONPO2: no arrows. Empty record: no sub-records.
    const std::vector<std::uint8_t> fire = {'F', 'I', 'R', 'E', 0, 0, 0, 0};
    CHECK(op::ObjectPos::parse(fire).value().conpo2().empty());
    CHECK(op::ObjectPos::parse(std::vector<std::uint8_t>{}).value().records.empty());
}

TEST_CASE("objectpos: malformed records are errors") {
    // A header cut short.
    CHECK_FALSE(op::ObjectPos::parse(std::vector<std::uint8_t>{'F', 'I', 'R', 'E', 0, 0, 4}).ok());
    // Data past the end.
    CHECK_FALSE(
        op::ObjectPos::parse(std::vector<std::uint8_t>{'F', 'I', 'R', 'E', 0, 0, 4, 0, 1, 2}).ok());
    // A CONPO2 size that is not a multiple of 3.
    CHECK_FALSE(op::ObjectPos::parse(
                    std::vector<std::uint8_t>{'C', 'O', 'N', 'P', 'O', '2', 4, 0, 1, 2, 3, 4})
                    .ok());
}

TEST_CASE("objectpos corpus") {
    const auto dir = anno::test::game_dir();
    if (!dir) {
        MESSAGE("skipping objectpos corpus: ANNO1503_GAME_DIR not set");
        return;
    }
    const auto src = anno::formats::GameSource::open(*dir);
    const auto buf = anno::test::read_file(src ? src.value().anlagen_path() : (*dir / "Anlagen.dat"));
    const auto file = anno::formats::anlagen::AnlagenFile::parse(buf);
    REQUIRE(file.ok());
    std::size_t with_record = 0, with_conpo2 = 0, arrows = 0;
    std::map<std::string, std::size_t> names;
    std::map<std::uint32_t, std::size_t> odd_side;
    for (const auto& e : file.value().entries) {
        const auto rec = e.record("OBJECTPOS");
        if (!rec)
            continue;
        ++with_record;
        const auto parsed = op::ObjectPos::parse(*rec);
        REQUIRE_MESSAGE(parsed.ok(), "entry " << e.id << ": " << parsed.error());
        const auto& o = parsed.value();
        const auto back = o.to_bytes();
        CHECK_MESSAGE(std::equal(back.begin(), back.end(), rec->begin(), rec->end()),
                      "entry " << e.id << " does not write back byte for byte");
        for (const auto& s : o.records)
            ++names[s.name_str()];
        const auto a = o.conpo2();
        if (!a.empty())
            ++with_conpo2;
        arrows += a.size();
        for (const auto& r : a)
            if (r.side > 3)
                ++odd_side[e.id];
    }
    CHECK(with_record == 426);
    CHECK(with_conpo2 == 184);
    CHECK(arrows == 852);
    CHECK(names == std::map<std::string, std::size_t>{{"AUSPOS", 15},
                                                      {"CONPO2", 184},
                                                      {"CONPOS", 1},
                                                      {"FIRE", 281},
                                                      {"HIMAP", 11},
                                                      {"SCHUSS", 102},
                                                      {"WPLANE", 60}});
    // The odd side bytes are kept (types 261 and 1571), as is CONPOS (1542, counted above).
    CHECK(odd_side == std::map<std::uint32_t, std::size_t>{{261, 1}, {1571, 1}});
    // Verify Stone Quarry (1201) WPLANE parses into 2 quads (ramp 0->0.70 + flat 0.70 terrace).
    if (const auto* q1201 = file.value().entry(1201u); q1201 != nullptr) {
        const auto rec = q1201->record("OBJECTPOS");
        REQUIRE(rec.has_value());
        const auto parsed = op::ObjectPos::parse(*rec);
        REQUIRE(parsed.ok());
        const auto wp = parsed.value().wplanes();
        REQUIRE(wp.size() == 2u);
        const auto h_entry = op::eval_wplane(wp, 3, 4, 0, 1.5f, 3.95f);
        const auto h_mid = op::eval_wplane(wp, 3, 4, 0, 1.5f, 3.45f);
        const auto h_top = op::eval_wplane(wp, 3, 4, 0, 1.5f, 2.5f);
        REQUIRE(h_entry.has_value());
        REQUIRE(h_mid.has_value());
        REQUIRE(h_top.has_value());
        CHECK(*h_entry < 0.1f);
        CHECK(*h_mid > 0.25f);
        CHECK(*h_mid < 0.45f);
        CHECK(std::fabs(*h_top - 0.7f) < 0.02f);
        // Rotated 90 deg (rot=1, 4x3 footprint): unrotated (1.5, 2.5) maps to local (2.5, 1.5)
        const auto h_rot1 = op::eval_wplane(wp, 3, 4, 1, 2.5f, 1.5f);
        REQUIRE(h_rot1.has_value());
        CHECK(std::fabs(*h_rot1 - 0.7f) < 0.02f);
    }
}

TEST_CASE("objectpos: WPLANE parse and eval_wplane types 0, 1, 2") {
    auto put_f32 = [](std::vector<std::uint8_t>& out, float v) {
        std::uint32_t b = 0;
        std::memcpy(&b, &v, 4);
        out.push_back(static_cast<std::uint8_t>(b & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((b >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((b >> 16) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((b >> 24) & 0xFFu));
    };
    auto append_quad = [&](std::vector<std::uint8_t>& out, std::uint8_t type,
                           const std::array<std::array<float, 3>, 4>& v) {
        out.push_back(type);
        out.push_back(0);
        out.push_back(0);
        out.push_back(0);
        for (const auto& p : v) {
            put_f32(out, p[0]);
            put_f32(out, p[1]);
            put_f32(out, p[2]);
        }
    };
    std::vector<std::uint8_t> rec = {'W', 'P', 'L', 'A', 'N', 'E', 104, 0};
    // Quad 0: type 1 ramp from z=4 (y=0.0) up to z=3 (y=0.7) over x=[1..2]
    append_quad(rec, 1, {{{1.0f, 0.0f, 4.0f}, {2.0f, 0.0f, 4.0f}, {2.0f, 0.7f, 3.0f}, {1.0f, 0.7f, 3.0f}}});
    // Quad 1: type 0 flat terrace at y=0.7 over x=[1..2], z=[2..3]
    append_quad(rec, 0, {{{1.0f, 0.7f, 3.0f}, {2.0f, 0.7f, 3.0f}, {2.0f, 0.7f, 2.0f}, {1.0f, 0.7f, 2.0f}}});
    const auto parsed = op::ObjectPos::parse(rec);
    REQUIRE(parsed.ok());
    const auto wp = parsed.value().wplanes();
    REQUIRE(wp.size() == 2u);
    CHECK(std::fabs(op::eval_wplane(wp, 3, 4, 0, 1.5f, 3.5f).value_or(-1.0f) - 0.35f) < 1e-4f);
    CHECK(std::fabs(op::eval_wplane(wp, 3, 4, 0, 1.5f, 2.5f).value_or(-1.0f) - 0.70f) < 1e-4f);
    CHECK_FALSE(op::eval_wplane(wp, 3, 4, 0, 0.2f, 2.5f).has_value());
}
