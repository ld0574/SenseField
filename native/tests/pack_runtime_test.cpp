#include "pack_lua_sandbox.h"
#include "pack_ocr.h"
#include "pack_primitives.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> make_frame(int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 255);
    for (int i = 0; i < w * h; ++i) {
        buf[static_cast<size_t>(i) * 4u + 0] = r;
        buf[static_cast<size_t>(i) * 4u + 1] = g;
        buf[static_cast<size_t>(i) * 4u + 2] = b;
        buf[static_cast<size_t>(i) * 4u + 3] = 255;
    }
    return buf;
}

void draw_block(std::vector<uint8_t> &rgba, int w, int h,
                int x0, int y0, int x1, int y1,
                uint8_t r, uint8_t g, uint8_t b) {
    for (int y = std::max(0, y0); y < std::min(h, y1); ++y) {
        for (int x = std::max(0, x0); x < std::min(w, x1); ++x) {
            size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            rgba[idx + 0] = r;
            rgba[idx + 1] = g;
            rgba[idx + 2] = b;
            rgba[idx + 3] = 255;
        }
    }
}

void test_sector_math() {
    int sector = 0;
    float pan = 0.0f;
    sf_sector_from_points(0.5f, 0.5f, 0.8f, 0.5f, 0.05f, &sector, &pan);
    assert(sector == 1 && pan > 0.99f);  /* Right */
    sf_sector_from_points(0.5f, 0.5f, 0.2f, 0.5f, 0.05f, &sector, &pan);
    assert(sector == 5 && pan < -0.99f); /* Left */
    sf_sector_from_points(0.5f, 0.5f, 0.5f, 0.2f, 0.05f, &sector, &pan);
    assert(sector == 3 && std::abs(pan) < 0.01f); /* Up */
    sf_sector_from_points(0.5f, 0.5f, 0.51f, 0.51f, 0.05f, &sector, &pan);
    assert(sector == 0); /* Within min_radius */
}

void test_state_watcher() {
    const int W = 160, H = 120;
    sf_rect roi{0.1f, 0.1f, 0.4f, 0.4f};

    auto frame_ready = make_frame(W, H, 20, 20, 20);
    draw_block(frame_ready, W, H, 16, 12, 48, 60, 240, 210, 40);
    draw_block(frame_ready, W, H, 48, 12, 80, 60, 30, 180, 70);

    auto frame_cooldown = make_frame(W, H, 20, 20, 20);
    draw_block(frame_cooldown, W, H, 16, 12, 80, 36, 40, 70, 220);
    draw_block(frame_cooldown, W, H, 16, 36, 80, 60, 180, 40, 180);

    auto frame_unknown = make_frame(W, H, 230, 230, 230);

    sf_state_template tpls[2]{};
    tpls[0].state_id = 1;
    std::strcpy(tpls[0].label, "my_turn");
    assert(sf_extract_roi_descriptor(frame_ready.data(), W, H, W * 4, roi, &tpls[0].descriptor) == 1);

    tpls[1].state_id = 2;
    std::strcpy(tpls[1].label, "waiting");
    assert(sf_extract_roi_descriptor(frame_cooldown.data(), W, H, W * 4, roi, &tpls[1].descriptor) == 1);

    sf_state_watcher_config cfg{};
    cfg.roi = roi;
    cfg.max_dhash_distance = 10;
    cfg.max_luma_mae = 0.15f;
    cfg.max_chroma_mae = 0.15f;
    cfg.min_margin = 0.05f;
    cfg.confirm_frames = 2;
    cfg.cooldown_ms = 1000;
    cfg.trigger_mode = SF_STATE_TRIGGER_ON_ENTER;

    sf_state_watcher *watcher = sf_state_watcher_create(&cfg, tpls, 2);
    assert(watcher != nullptr);

    sf_state_observation obs{};
    /* Frame 1: candidate streak = 1 -> not yet confirmed */
    assert(sf_state_watcher_step(watcher, frame_ready.data(), W, H, W * 4, 1000, &obs) == 1);
    assert(obs.state_id == 0 && obs.triggered == 0);

    /* Frame 2: confirmed -> enters state 1 and triggers */
    assert(sf_state_watcher_step(watcher, frame_ready.data(), W, H, W * 4, 1100, &obs) == 1);
    assert(obs.state_id == 1 && obs.changed == 1 && obs.triggered == 1);
    assert(std::strcmp(obs.label, "my_turn") == 0);

    /* Frame 3: stays in state 1 -> no repeat trigger */
    assert(sf_state_watcher_step(watcher, frame_ready.data(), W, H, W * 4, 1200, &obs) == 1);
    assert(obs.state_id == 1 && obs.changed == 0 && obs.triggered == 0);

    /* Unmatched frame stays silent -> transitions to unknown (0) without firing ON_ENTER */
    assert(sf_state_watcher_step(watcher, frame_unknown.data(), W, H, W * 4, 2500, &obs) == 1);
    assert(sf_state_watcher_step(watcher, frame_unknown.data(), W, H, W * 4, 2600, &obs) == 1);
    assert(obs.state_id == 0 && obs.changed == 1 && obs.triggered == 0);

    sf_state_watcher_destroy(watcher);
}

void test_ocr_gate() {
    const int W = 120, H = 80;
    sf_ocr_gate_config cfg{};
    cfg.roi = {0.2f, 0.2f, 0.5f, 0.3f};
    cfg.min_interval_ms = 500;
    cfg.min_dhash_diff = 4;
    cfg.min_luma_delta = 0.08f;
    cfg.confirm_frames = 2;
    cfg.cooldown_ms = 1000;

    sf_ocr_gate *gate = sf_ocr_gate_create(&cfg);
    assert(gate != nullptr);

    auto f1 = make_frame(W, H, 30, 30, 30);
    draw_block(f1, W, H, 24, 16, 54, 40, 220, 220, 220);

    /* First frame always runs */
    assert(sf_ocr_gate_should_run(gate, f1.data(), W, H, W * 4, 1000) == 1);
    /* Too soon -> skipped */
    assert(sf_ocr_gate_should_run(gate, f1.data(), W, H, W * 4, 1200) == 0);
    /* Interval passed, but identical pixels -> skipped */
    assert(sf_ocr_gate_should_run(gate, f1.data(), W, H, W * 4, 2000) == 0);

    /* Pixels change -> runs */
    auto f2 = make_frame(W, H, 30, 30, 30);
    draw_block(f2, W, H, 54, 16, 84, 40, 220, 220, 220);
    assert(sf_ocr_gate_should_run(gate, f2.data(), W, H, W * 4, 2100) == 1);

    /* Text stability confirmation */
    sf_ocr_observation obs{};
    assert(sf_ocr_gate_submit_text(gate, "金币 50", 0.92f, 2100, &obs) == 1);
    assert(obs.triggered == 0);
    assert(sf_ocr_gate_submit_text(gate, "金币 50", 0.95f, 2600, &obs) == 1);
    assert(obs.changed == 1 && obs.triggered == 1);
    assert(std::strcmp(obs.text, "金币 50") == 0);

    sf_ocr_gate_destroy(gate);
}

void test_lua_sandbox_security_and_rules() {
    sf_lua_limits limits{};
    sf_lua_default_limits(&limits);
    char err[SF_LUA_MAX_ERROR_BYTES]{};

    /* 1. Binary bytecode rejected */
    const char bytecode[] = "\x1bLuaQ";
    sf_lua_sandbox *bad = nullptr;
    assert(sf_lua_sandbox_create(bytecode, sizeof(bytecode) - 1, &limits, &bad, err, sizeof(err)) == SF_LUA_ERR_FORBIDDEN);
    assert(bad == nullptr);

    /* 2. Forbidden OS/IO/package/debug/coroutine/load globals are strictly nil */
    const char *probe_script = R"(
function on_frame(obs, state)
    local forbidden = {
        io = io, os = os, package = package, debug = debug, coroutine = coroutine,
        require = require, dofile = dofile, loadfile = loadfile, load = load,
        getmetatable = getmetatable, setmetatable = setmetatable,
        rawset = rawset, collectgarbage = collectgarbage,
        dump = string.dump
    }
    for k, v in pairs(forbidden) do
        if v ~= nil then
            error("leaked:" .. k)
        end
    end
    return {
        { kind = "state", text = "沙盒校验通过", direction = 3, pan = 0.0, haptic = 1, tone = 1, priority = 60 }
    }
end
)";
    sf_lua_sandbox *sb = nullptr;
    int rc = sf_lua_sandbox_create(probe_script, std::strlen(probe_script), &limits, &sb, err, sizeof(err));
    assert(rc == SF_LUA_OK && sb != nullptr);

    sf_frame_observation obs{};
    obs.timestamp_ms = 1000;
    obs.screen_width = 1920;
    obs.screen_height = 1080;
    sf_cue_intent intents[SF_LUA_MAX_INTENTS]{};
    int count = 0;
    rc = sf_lua_sandbox_step(sb, &obs, intents, SF_LUA_MAX_INTENTS, &count);
    assert(rc == SF_LUA_OK && count == 1);
    assert(std::strcmp(intents[0].kind, "state") == 0);
    assert(std::strcmp(intents[0].text, "沙盒校验通过") == 0);
    assert(intents[0].direction == 3);
    sf_lua_sandbox_destroy(sb);

    /* 3. Infinite loop triggers timeout and trips circuit breaker after 3 faults */
    const char *loop_script = R"(
function on_frame(obs, state)
    while true do end
end
)";
    limits.max_instructions = 5000;
    limits.max_frame_ms = 5;
    limits.max_consecutive_faults = 3;
    rc = sf_lua_sandbox_create(loop_script, std::strlen(loop_script), &limits, &sb, err, sizeof(err));
    assert(rc == SF_LUA_OK && sb != nullptr);
    assert(sf_lua_sandbox_step(sb, &obs, intents, SF_LUA_MAX_INTENTS, &count) == SF_LUA_ERR_TIMEOUT);
    assert(sf_lua_sandbox_step(sb, &obs, intents, SF_LUA_MAX_INTENTS, &count) == SF_LUA_ERR_TIMEOUT);
    assert(sf_lua_sandbox_step(sb, &obs, intents, SF_LUA_MAX_INTENTS, &count) == SF_LUA_ERR_TIMEOUT);
    /* 4th call must immediately return SF_LUA_ERR_TRIPPED */
    assert(sf_lua_sandbox_step(sb, &obs, intents, SF_LUA_MAX_INTENTS, &count) == SF_LUA_ERR_TRIPPED);
    sf_lua_stats stats{};
    sf_lua_sandbox_read_stats(sb, &stats);
    assert(stats.tripped == 1 && stats.consecutive_faults == 3);
    sf_lua_sandbox_destroy(sb);

    /* 4. Memory bomb hits 2 MiB allocator cap cleanly without crashing */
    const char *oom_script = R"(
function on_frame(obs, state)
    state.junk = state.junk or {}
    local chunk = string.rep("x", 65536)
    for i = 1, 100 do
        state.junk[#state.junk + 1] = chunk .. tostring(i)
    end
    return {}
end
)";
    limits.max_memory_bytes = 256 * 1024;
    limits.max_instructions = 200000;
    limits.max_frame_ms = 50;
    rc = sf_lua_sandbox_create(oom_script, std::strlen(oom_script), &limits, &sb, err, sizeof(err));
    assert(rc == SF_LUA_OK && sb != nullptr);
    rc = sf_lua_sandbox_step(sb, &obs, intents, SF_LUA_MAX_INTENTS, &count);
    assert(rc == SF_LUA_ERR_MEMORY);
    sf_lua_sandbox_destroy(sb);

    /* 5. Real stateful game rule: Doudizhu turn + OCR + highlight */
    const char *game_script = R"(
function on_frame(obs, state)
    local out = {}
    for _, s in ipairs(obs.states) do
        if s.watcher_id == "turn_badge" and s.triggered and s.label == "my_turn" then
            state.turn_count = (state.turn_count or 0) + 1
            out[#out + 1] = {
                kind = "state",
                text = "轮到你出牌，第" .. tostring(state.turn_count) .. "轮",
                direction = 0,
                haptic = 2,
                tone = 2,
                priority = 80,
                highlight = { x = 0.25, y = 0.72, w = 0.5, h = 0.2, label = "出牌区" }
            }
        end
    end
    for _, o in ipairs(obs.ocr) do
        if o.watcher_id == "timer" and o.triggered then
            local sec = tonumber(o.text)
            if sec and sec <= 5 then
                out[#out + 1] = {
                    kind = "ocr",
                    text = "还剩" .. tostring(sec) .. "秒",
                    tone = 3,
                    haptic = 3,
                    priority = 95
                }
            end
        end
    end
    return out
end
)";
    sf_lua_default_limits(&limits);
    rc = sf_lua_sandbox_create(game_script, std::strlen(game_script), &limits, &sb, err, sizeof(err));
    assert(rc == SF_LUA_OK && sb != nullptr);

    sf_state_input state_in{};
    std::strcpy(state_in.watcher_id, "turn_badge");
    state_in.state_id = 1;
    std::strcpy(state_in.label, "my_turn");
    state_in.confidence = 0.96f;
    state_in.changed = 1;
    state_in.triggered = 1;

    sf_ocr_input ocr_in{};
    std::strcpy(ocr_in.watcher_id, "timer");
    std::strcpy(ocr_in.text, "4");
    ocr_in.confidence = 0.95f;
    ocr_in.changed = 1;
    ocr_in.triggered = 1;

    obs.states = &state_in;
    obs.state_count = 1;
    obs.ocr = &ocr_in;
    obs.ocr_count = 1;

    rc = sf_lua_sandbox_step(sb, &obs, intents, SF_LUA_MAX_INTENTS, &count);
    assert(rc == SF_LUA_OK && count == 2);
    assert(std::strcmp(intents[0].text, "轮到你出牌，第1轮") == 0);
    assert(intents[0].has_highlight == 1 && std::strcmp(intents[0].highlight_label, "出牌区") == 0);
    assert(std::strcmp(intents[1].text, "还剩4秒") == 0 && intents[1].priority == 95);

    /* Second frame verifies persistent state incremented */
    obs.ocr_count = 0;
    rc = sf_lua_sandbox_step(sb, &obs, intents, SF_LUA_MAX_INTENTS, &count);
    assert(rc == SF_LUA_OK && count == 1);
    assert(std::strcmp(intents[0].text, "轮到你出牌，第2轮") == 0);

    sf_lua_sandbox_destroy(sb);
}

void test_hud_ocr_digits_and_chroma_filter() {
    const int w = 160, h = 64;
    std::vector<uint8_t> img(static_cast<size_t>(w * h * 4), 0);
    for (int i = 0; i < w * h; ++i) {
        img[static_cast<size_t>(i * 4 + 0)] = 20;
        img[static_cast<size_t>(i * 4 + 1)] = 35;
        img[static_cast<size_t>(i * 4 + 2)] = 38;
        img[static_cast<size_t>(i * 4 + 3)] = 255;
    }
    auto paint_block = [&](int x0, int y0, int bw, int bh, uint8_t r, uint8_t g, uint8_t b) {
        for (int y = y0; y < y0 + bh; ++y) {
            for (int x = x0; x < x0 + bw; ++x) {
                if (x < 0 || x >= w || y < 0 || y >= h) continue;
                const size_t o = static_cast<size_t>((y * w + x) * 4);
                img[o + 0] = r;
                img[o + 1] = g;
                img[o + 2] = b;
            }
        }
    };
    // Paint a vivid golden coin icon on the left (must be rejected by chroma filter).
    paint_block(12, 18, 22, 22, 240, 195, 45);
    // Paint crisp white '1' and '8' on the right.
    paint_block(56, 14, 6, 32, 248, 244, 226);   // '1' stem
    paint_block(52, 18, 5, 4, 248, 244, 226);    // '1' top flag
    paint_block(52, 42, 14, 4, 248, 244, 226);   // '1' foot
    // '8' with 2 clear interior holes
    paint_block(78, 14, 22, 32, 248, 244, 226);
    paint_block(83, 19, 12, 8, 20, 35, 38);      // upper hole
    paint_block(83, 32, 12, 9, 20, 35, 38);      // lower hole

    sf_ocr_read_config cfg{};
    sf_ocr_default_read_config(&cfg);
    cfg.allow_dash = 0;
    sf_ocr_read_result res{};
    assert(sf_ocr_read_hud(img.data(), w, h, w * 4, &cfg, nullptr, 0, &res) == 1);
    assert(std::strcmp(res.text, "18") == 0);
    assert(res.glyph_count == 2 && res.confidence > 0.7f);
}

}  // namespace

int main() {
    test_sector_math();
    test_state_watcher();
    test_ocr_gate();
    test_hud_ocr_digits_and_chroma_filter();
    test_lua_sandbox_security_and_rules();
    std::printf("pack_runtime_test passed\n");
    return 0;
}
