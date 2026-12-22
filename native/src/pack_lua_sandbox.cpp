#include "pack_lua_sandbox.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

namespace {

constexpr size_t kMinMemoryBytes = 64u * 1024u;
constexpr size_t kDefaultMemoryBytes = 2u * 1024u * 1024u;
constexpr size_t kMaxMemoryBytes = 4u * 1024u * 1024u;
constexpr int kHookCheckInterval = 1000;
constexpr const char *kStateRegistryKey = "sf_pack_persistent_state";

struct SandboxAllocator {
    size_t limit_bytes = kDefaultMemoryBytes;
    size_t current_bytes = 0;
    size_t peak_bytes = 0;
    bool oom_hit = false;
};

struct FrameGuard {
    std::chrono::steady_clock::time_point deadline;
    int remaining_instructions = 50000;
    bool timed_out = false;
};

void *bounded_lua_alloc(void *ud, void *ptr, size_t osize, size_t nsize) {
    auto *alloc = static_cast<SandboxAllocator *>(ud);
    if (nsize == 0) {
        if (ptr) {
            alloc->current_bytes = (alloc->current_bytes >= osize) ? (alloc->current_bytes - osize) : 0;
            std::free(ptr);
        }
        return nullptr;
    }
    const size_t old_bytes = ptr ? osize : 0;
    if (nsize > alloc->limit_bytes) {
        alloc->oom_hit = true;
        return nullptr;
    }
    const size_t base = (alloc->current_bytes >= old_bytes) ? (alloc->current_bytes - old_bytes) : 0;
    if (base > alloc->limit_bytes - nsize) {
        alloc->oom_hit = true;
        return nullptr;
    }
    void *next = std::realloc(ptr, nsize);
    if (!next) {
        alloc->oom_hit = true;
        return nullptr;
    }
    alloc->current_bytes = base + nsize;
    if (alloc->current_bytes > alloc->peak_bytes) {
        alloc->peak_bytes = alloc->current_bytes;
    }
    return next;
}

void copy_utf8_bounded(char *dst, size_t capacity, const char *src) {
    if (!dst || capacity == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = 0;
    while (src[len] != '\0' && len + 1 < capacity) {
        unsigned char c = static_cast<unsigned char>(src[len]);
        dst[len] = (c < 0x20u) ? ' ' : static_cast<char>(c);
        ++len;
    }
    /* Only trim a trailing incomplete multi-byte UTF-8 sequence when truncated. */
    if (src[len] != '\0') {
        while (len > 0 && (static_cast<unsigned char>(dst[len - 1]) & 0xC0u) == 0x80u) {
            --len;
        }
        if (len > 0) {
            unsigned char lead = static_cast<unsigned char>(dst[len - 1]);
            size_t expected = 1;
            if ((lead & 0xE0u) == 0xC0u) expected = 2;
            else if ((lead & 0xF0u) == 0xE0u) expected = 3;
            else if ((lead & 0xF8u) == 0xF0u) expected = 4;
            if (expected > 1) {
                --len;
            }
        }
    }
    dst[len] = '\0';
}

bool valid_highlight_rect(sf_rect r) {
    return std::isfinite(r.x) && std::isfinite(r.y) &&
           std::isfinite(r.w) && std::isfinite(r.h) &&
           r.x >= 0.0f && r.y >= 0.0f &&
           r.w > 0.0f && r.h > 0.0f &&
           r.x + r.w <= 1.001f && r.y + r.h <= 1.001f;
}

}  // namespace

struct sf_lua_sandbox {
    lua_State *L = nullptr;
    SandboxAllocator allocator{};
    sf_lua_limits limits{};
    FrameGuard guard{};
    sf_lua_stats stats{};
    int active_guard = 0;
};

namespace {

void instruction_limit_hook(lua_State *L, lua_Debug *) {
    sf_lua_sandbox *sb = nullptr;
    lua_getallocf(L, reinterpret_cast<void **>(&sb));
    /* Retrieve sandbox pointer from extra space. */
    sf_lua_sandbox **extra = reinterpret_cast<sf_lua_sandbox **>(lua_getextraspace(L));
    sb = extra ? *extra : nullptr;
    if (!sb || !sb->active_guard) return;
    sb->guard.remaining_instructions -= kHookCheckInterval;
    if (sb->guard.remaining_instructions <= 0 ||
        std::chrono::steady_clock::now() >= sb->guard.deadline) {
        sb->guard.timed_out = true;
        luaL_error(L, "sf_lua_timeout");
    }
}

/*
 * Open ONLY pure computational standard libraries and strip all dynamic-load,
 * metatable-escape, GC-control, or bytecode-dump APIs.
 * Note: io, os, package, debug, and coroutine C sources are physically excluded
 * from compilation in CMakeLists.txt as defense-in-depth.
 */
void open_safe_libraries(lua_State *L) {
    luaL_requiref(L, "_G", luaopen_base, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1);
    lua_pop(L, 1);

    /* Remove dangerous base globals. */
    static const char *kRemovedBase[] = {
        "dofile", "loadfile", "load", "loadstring", "collectgarbage",
        "getmetatable", "setmetatable", "rawget", "rawset", "rawequal",
        "rawlen", "require", "module", "io", "os", "package", "debug",
        "coroutine", "print", "warn", "_G"
    };
    for (const char *name : kRemovedBase) {
        lua_pushnil(L);
        lua_setglobal(L, name);
    }

    /* Strip string.dump to prevent bytecode extraction/manipulation. */
    lua_getglobal(L, "string");
    if (lua_istable(L, -1)) {
        lua_pushnil(L);
        lua_setfield(L, -2, "dump");
    }
    lua_pop(L, 1);
}

sf_lua_limits sanitize_limits(const sf_lua_limits *in) {
    sf_lua_limits out{};
    sf_lua_default_limits(&out);
    if (!in) return out;
    if (in->max_memory_bytes > 0) {
        out.max_memory_bytes = std::clamp(in->max_memory_bytes, kMinMemoryBytes, kMaxMemoryBytes);
    }
    if (in->max_instructions > 0) {
        out.max_instructions = std::clamp(in->max_instructions, 1000, 200000);
    }
    if (in->max_frame_ms > 0) {
        out.max_frame_ms = std::clamp(in->max_frame_ms, 1, 50);
    }
    if (in->max_consecutive_faults > 0) {
        out.max_consecutive_faults = std::clamp(in->max_consecutive_faults, 1, 20);
    }
    if (in->max_intents_per_frame > 0) {
        out.max_intents_per_frame = std::clamp(in->max_intents_per_frame, 1, SF_LUA_MAX_INTENTS);
    }
    return out;
}

void push_observation_table(lua_State *L, const sf_frame_observation *obs) {
    lua_createtable(L, 0, 6);
    lua_pushinteger(L, static_cast<lua_Integer>(obs->timestamp_ms));
    lua_setfield(L, -2, "timestamp_ms");
    lua_pushinteger(L, obs->screen_width);
    lua_setfield(L, -2, "screen_width");
    lua_pushinteger(L, obs->screen_height);
    lua_setfield(L, -2, "screen_height");

    /* detections */
    const int det_count = (obs->detections && obs->detection_count > 0)
            ? std::min(obs->detection_count, 64) : 0;
    lua_createtable(L, det_count, 0);
    for (int i = 0; i < det_count; ++i) {
        const auto &d = obs->detections[i];
        lua_createtable(L, 0, 10);
        lua_pushstring(L, d.label);
        lua_setfield(L, -2, "label");
        lua_pushinteger(L, d.class_id);
        lua_setfield(L, -2, "class_id");
        lua_pushnumber(L, d.confidence);
        lua_setfield(L, -2, "confidence");
        lua_pushnumber(L, d.bbox.x);
        lua_setfield(L, -2, "x");
        lua_pushnumber(L, d.bbox.y);
        lua_setfield(L, -2, "y");
        lua_pushnumber(L, d.bbox.w);
        lua_setfield(L, -2, "w");
        lua_pushnumber(L, d.bbox.h);
        lua_setfield(L, -2, "h");
        lua_pushinteger(L, d.sector);
        lua_setfield(L, -2, "sector");
        lua_pushnumber(L, d.pan);
        lua_setfield(L, -2, "pan");
        lua_pushnumber(L, d.distance);
        lua_setfield(L, -2, "distance");
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "detections");

    /* states */
    const int state_count = (obs->states && obs->state_count > 0)
            ? std::min(obs->state_count, 32) : 0;
    lua_createtable(L, state_count, 0);
    for (int i = 0; i < state_count; ++i) {
        const auto &s = obs->states[i];
        lua_createtable(L, 0, 7);
        lua_pushstring(L, s.watcher_id);
        lua_setfield(L, -2, "watcher_id");
        lua_pushinteger(L, s.state_id);
        lua_setfield(L, -2, "state_id");
        lua_pushinteger(L, s.prev_state_id);
        lua_setfield(L, -2, "prev_state_id");
        lua_pushstring(L, s.label);
        lua_setfield(L, -2, "label");
        lua_pushnumber(L, s.confidence);
        lua_setfield(L, -2, "confidence");
        lua_pushboolean(L, s.changed != 0);
        lua_setfield(L, -2, "changed");
        lua_pushboolean(L, s.triggered != 0);
        lua_setfield(L, -2, "triggered");
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "states");

    /* ocr */
    const int ocr_count = (obs->ocr && obs->ocr_count > 0)
            ? std::min(obs->ocr_count, 16) : 0;
    lua_createtable(L, ocr_count, 0);
    for (int i = 0; i < ocr_count; ++i) {
        const auto &o = obs->ocr[i];
        lua_createtable(L, 0, 5);
        lua_pushstring(L, o.watcher_id);
        lua_setfield(L, -2, "watcher_id");
        lua_pushstring(L, o.text);
        lua_setfield(L, -2, "text");
        lua_pushnumber(L, o.confidence);
        lua_setfield(L, -2, "confidence");
        lua_pushboolean(L, o.changed != 0);
        lua_setfield(L, -2, "changed");
        lua_pushboolean(L, o.triggered != 0);
        lua_setfield(L, -2, "triggered");
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "ocr");
}

bool parse_intent_table(lua_State *L, int idx, sf_cue_intent *out) {
    if (!lua_istable(L, idx)) return false;
    std::memset(out, 0, sizeof(*out));
    out->pan = std::numeric_limits<float>::quiet_NaN();
    out->priority = 50;
    out->cooldown_ms = 2000;
    out->ttl_ms = 3000;

    lua_getfield(L, idx, "kind");
    if (lua_isstring(L, -1)) {
        copy_utf8_bounded(out->kind, sizeof(out->kind), lua_tostring(L, -1));
    } else {
        copy_utf8_bounded(out->kind, sizeof(out->kind), "custom");
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "text");
    if (lua_isstring(L, -1)) {
        copy_utf8_bounded(out->text, sizeof(out->text), lua_tostring(L, -1));
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "direction");
    if (lua_isinteger(L, -1)) {
        out->direction = std::clamp(static_cast<int>(lua_tointeger(L, -1)), 0, 8);
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "pan");
    if (lua_isnumber(L, -1)) {
        float p = static_cast<float>(lua_tonumber(L, -1));
        if (std::isfinite(p)) out->pan = std::clamp(p, -1.0f, 1.0f);
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "haptic");
    if (lua_isinteger(L, -1)) {
        out->haptic = std::clamp(static_cast<int>(lua_tointeger(L, -1)), 0, 3);
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "tone");
    if (lua_isinteger(L, -1)) {
        out->tone = std::clamp(static_cast<int>(lua_tointeger(L, -1)), 0, 3);
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "priority");
    if (lua_isinteger(L, -1)) {
        out->priority = std::clamp(static_cast<int>(lua_tointeger(L, -1)), 0, 100);
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "cooldown_ms");
    if (lua_isinteger(L, -1)) {
        out->cooldown_ms = std::clamp(static_cast<int>(lua_tointeger(L, -1)), 250, 60000);
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "ttl_ms");
    if (lua_isinteger(L, -1)) {
        out->ttl_ms = std::clamp(static_cast<int>(lua_tointeger(L, -1)), 500, 15000);
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "highlight");
    if (lua_istable(L, -1)) {
        sf_rect r{};
        lua_getfield(L, -1, "x"); r.x = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
        lua_getfield(L, -1, "y"); r.y = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
        lua_getfield(L, -1, "w"); r.w = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
        lua_getfield(L, -1, "h"); r.h = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
        if (valid_highlight_rect(r)) {
            out->has_highlight = 1;
            out->highlight_rect = r;
            lua_getfield(L, -1, "label");
            if (lua_isstring(L, -1)) {
                copy_utf8_bounded(out->highlight_label, sizeof(out->highlight_label), lua_tostring(L, -1));
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    /* Reject empty no-op intents. */
    return out->text[0] != '\0' || out->tone > 0 || out->haptic > 0 || out->has_highlight != 0;
}

}  // namespace

extern "C" void sf_lua_default_limits(sf_lua_limits *limits) {
    if (!limits) return;
    limits->max_memory_bytes = kDefaultMemoryBytes;
    limits->max_instructions = 50000;
    limits->max_frame_ms = 5;
    limits->max_consecutive_faults = 3;
    limits->max_intents_per_frame = 4;
}

extern "C" int sf_lua_sandbox_create(
        const char *source, size_t source_len,
        const sf_lua_limits *limits,
        sf_lua_sandbox **out_sandbox,
        char *err_buf, size_t err_buf_len) {
    if (out_sandbox) *out_sandbox = nullptr;
    if (err_buf && err_buf_len > 0) err_buf[0] = '\0';
    if (!source || source_len == 0 || source_len > 128u * 1024u || !out_sandbox) {
        copy_utf8_bounded(err_buf, err_buf_len, "invalid lua source argument");
        return SF_LUA_ERR_INVALID_ARG;
    }
    /* Reject Lua binary bytecode unconditionally (text-only chunks). */
    if (static_cast<unsigned char>(source[0]) == 0x1Bu) {
        copy_utf8_bounded(err_buf, err_buf_len, "binary lua bytecode is forbidden");
        return SF_LUA_ERR_FORBIDDEN;
    }

    auto *sb = new (std::nothrow) sf_lua_sandbox;
    if (!sb) {
        copy_utf8_bounded(err_buf, err_buf_len, "out of host memory");
        return SF_LUA_ERR_MEMORY;
    }
    sb->limits = sanitize_limits(limits);
    sb->allocator.limit_bytes = sb->limits.max_memory_bytes;
    sb->L = lua_newstate(bounded_lua_alloc, &sb->allocator);
    if (!sb->L) {
        delete sb;
        copy_utf8_bounded(err_buf, err_buf_len, "lua_newstate failed");
        return SF_LUA_ERR_MEMORY;
    }
    *reinterpret_cast<sf_lua_sandbox **>(lua_getextraspace(sb->L)) = sb;
    open_safe_libraries(sb->L);

    /* Create persistent state table stored in Lua registry. */
    lua_newtable(sb->L);
    lua_setfield(sb->L, LUA_REGISTRYINDEX, kStateRegistryKey);

    /* Load text-only chunk ("t"). */
    const int load_rc = luaL_loadbufferx(sb->L, source, source_len, "rules.lua", "t");
    if (load_rc != LUA_OK) {
        const char *msg = lua_tostring(sb->L, -1);
        copy_utf8_bounded(err_buf, err_buf_len, msg ? msg : "syntax error");
        lua_close(sb->L);
        delete sb;
        return (load_rc == LUA_ERRMEM) ? SF_LUA_ERR_MEMORY : SF_LUA_ERR_SYNTAX;
    }

    /* Execute top-level script under the same instruction & wall-clock guard. */
    sb->allocator.oom_hit = false;
    sb->guard.timed_out = false;
    sb->guard.remaining_instructions = sb->limits.max_instructions;
    sb->guard.deadline = std::chrono::steady_clock::now() +
                         std::chrono::milliseconds(std::max(sb->limits.max_frame_ms, 10));
    sb->active_guard = 1;
    lua_sethook(sb->L, instruction_limit_hook, LUA_MASKCOUNT, kHookCheckInterval);
    const int init_rc = lua_pcall(sb->L, 0, 0, 0);
    lua_sethook(sb->L, nullptr, 0, 0);
    sb->active_guard = 0;

    if (init_rc != LUA_OK) {
        const char *msg = lua_tostring(sb->L, -1);
        copy_utf8_bounded(err_buf, err_buf_len, msg ? msg : "init runtime error");
        int code = SF_LUA_ERR_RUNTIME;
        if (sb->guard.timed_out) code = SF_LUA_ERR_TIMEOUT;
        else if (init_rc == LUA_ERRMEM || sb->allocator.oom_hit) code = SF_LUA_ERR_MEMORY;
        lua_close(sb->L);
        delete sb;
        return code;
    }

    /* Require global function on_frame(obs, state). */
    lua_getglobal(sb->L, "on_frame");
    const bool has_entry = lua_isfunction(sb->L, -1);
    lua_pop(sb->L, 1);
    if (!has_entry) {
        copy_utf8_bounded(err_buf, err_buf_len, "rules.lua must define function on_frame(obs, state)");
        lua_close(sb->L);
        delete sb;
        return SF_LUA_ERR_SYNTAX;
    }

    sb->stats.memory_bytes = sb->allocator.current_bytes;
    sb->stats.peak_memory_bytes = sb->allocator.peak_bytes;
    *out_sandbox = sb;
    return SF_LUA_OK;
}

extern "C" void sf_lua_sandbox_reset(sf_lua_sandbox *sandbox) {
    if (!sandbox || !sandbox->L) return;
    lua_newtable(sandbox->L);
    lua_setfield(sandbox->L, LUA_REGISTRYINDEX, kStateRegistryKey);
    lua_gc(sandbox->L, LUA_GCCOLLECT, 0);
    sandbox->stats.consecutive_faults = 0;
    sandbox->stats.tripped = 0;
    sandbox->stats.last_error[0] = '\0';
    sandbox->stats.memory_bytes = sandbox->allocator.current_bytes;
}

extern "C" void sf_lua_sandbox_destroy(sf_lua_sandbox *sandbox) {
    if (!sandbox) return;
    if (sandbox->L) {
        lua_close(sandbox->L);
        sandbox->L = nullptr;
    }
    delete sandbox;
}

extern "C" int sf_lua_sandbox_step(
        sf_lua_sandbox *sandbox,
        const sf_frame_observation *obs,
        sf_cue_intent *out_intents, int capacity,
        int *out_count) {
    if (out_count) *out_count = 0;
    if (!sandbox || !sandbox->L || !obs || !out_count) return SF_LUA_ERR_INVALID_ARG;
    if (sandbox->stats.tripped) return SF_LUA_ERR_TRIPPED;

    lua_State *L = sandbox->L;
    const auto started = std::chrono::steady_clock::now();
    sandbox->allocator.oom_hit = false;
    sandbox->guard.timed_out = false;
    sandbox->guard.remaining_instructions = sandbox->limits.max_instructions;
    sandbox->guard.deadline = started + std::chrono::milliseconds(sandbox->limits.max_frame_ms);

    const int top_before = lua_gettop(L);
    lua_getglobal(L, "on_frame");
    if (!lua_isfunction(L, -1)) {
        lua_settop(L, top_before);
        copy_utf8_bounded(sandbox->stats.last_error, sizeof(sandbox->stats.last_error), "on_frame missing");
        sandbox->stats.consecutive_faults++;
        if (sandbox->stats.consecutive_faults >= sandbox->limits.max_consecutive_faults) {
            sandbox->stats.tripped = 1;
        }
        return SF_LUA_ERR_RUNTIME;
    }

    push_observation_table(L, obs);
    lua_getfield(L, LUA_REGISTRYINDEX, kStateRegistryKey);

    sandbox->active_guard = 1;
    lua_sethook(L, instruction_limit_hook, LUA_MASKCOUNT, kHookCheckInterval);
    const int rc = lua_pcall(L, 2, 1, 0);
    lua_sethook(L, nullptr, 0, 0);
    sandbox->active_guard = 0;

    const auto finished = std::chrono::steady_clock::now();
    sandbox->stats.last_elapsed_us =
            std::chrono::duration_cast<std::chrono::microseconds>(finished - started).count();

    if (rc != LUA_OK) {
        const char *msg = lua_tostring(L, -1);
        copy_utf8_bounded(sandbox->stats.last_error, sizeof(sandbox->stats.last_error),
                          msg ? msg : "lua runtime error");
        lua_settop(L, top_before);
        lua_gc(L, LUA_GCCOLLECT, 0);
        sandbox->stats.memory_bytes = sandbox->allocator.current_bytes;
        sandbox->stats.peak_memory_bytes = sandbox->allocator.peak_bytes;
        sandbox->stats.consecutive_faults++;
        if (sandbox->stats.consecutive_faults >= sandbox->limits.max_consecutive_faults) {
            sandbox->stats.tripped = 1;
        }
        if (sandbox->guard.timed_out) return SF_LUA_ERR_TIMEOUT;
        if (rc == LUA_ERRMEM || sandbox->allocator.oom_hit) return SF_LUA_ERR_MEMORY;
        return SF_LUA_ERR_RUNTIME;
    }

    int written = 0;
    const int max_out = std::min(std::max(0, capacity), sandbox->limits.max_intents_per_frame);
    if (out_intents && max_out > 0 && lua_istable(L, -1)) {
        const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, -1));
        if (n > 0) {
            for (lua_Integer i = 1; i <= n && written < max_out; ++i) {
                lua_rawgeti(L, -1, i);
                sf_cue_intent intent{};
                if (parse_intent_table(L, lua_gettop(L), &intent)) {
                    out_intents[written++] = intent;
                }
                lua_pop(L, 1);
            }
        } else {
            /* Also accept a single intent table returned directly. */
            sf_cue_intent intent{};
            if (parse_intent_table(L, lua_gettop(L), &intent)) {
                out_intents[written++] = intent;
            }
        }
    }

    lua_settop(L, top_before);
    sandbox->stats.consecutive_faults = 0;
    sandbox->stats.last_error[0] = '\0';
    sandbox->stats.memory_bytes = sandbox->allocator.current_bytes;
    sandbox->stats.peak_memory_bytes = sandbox->allocator.peak_bytes;
    *out_count = written;
    return SF_LUA_OK;
}

extern "C" void sf_lua_sandbox_read_stats(const sf_lua_sandbox *sandbox, sf_lua_stats *out_stats) {
    if (!out_stats) return;
    std::memset(out_stats, 0, sizeof(*out_stats));
    if (!sandbox) return;
    *out_stats = sandbox->stats;
}
