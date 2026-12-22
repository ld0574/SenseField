#ifndef SENSEFIELD_PACK_LUA_SANDBOX_H
#define SENSEFIELD_PACK_LUA_SANDBOX_H

#include "pack_primitives.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SF_LUA_MAX_INTENTS 8
#define SF_LUA_MAX_KIND_BYTES 32
#define SF_LUA_MAX_TEXT_BYTES 96
#define SF_LUA_MAX_ERROR_BYTES 192

enum sf_lua_status {
    SF_LUA_OK = 0,
    SF_LUA_ERR_SYNTAX = 1,
    SF_LUA_ERR_RUNTIME = 2,
    SF_LUA_ERR_TIMEOUT = 3,
    SF_LUA_ERR_MEMORY = 4,
    SF_LUA_ERR_TRIPPED = 5,
    SF_LUA_ERR_INVALID_ARG = 6,
    SF_LUA_ERR_FORBIDDEN = 7
};

typedef struct sf_lua_limits {
    size_t max_memory_bytes;     /* Default: 2 MiB; clamped [64 KiB, 4 MiB]. */
    int max_instructions;        /* Default: 50000 VM ops per frame. */
    int max_frame_ms;            /* Default: 5 ms hard wall-clock budget. */
    int max_consecutive_faults;  /* Default: 3 consecutive errors trip breaker. */
    int max_intents_per_frame;   /* Default: 4; hard cap SF_LUA_MAX_INTENTS. */
} sf_lua_limits;

typedef struct sf_detection_input {
    char label[SF_MAX_LABEL_BYTES];
    int class_id;
    float confidence;
    sf_rect bbox;
    int sector;
    float pan;
    float distance;
} sf_detection_input;

typedef struct sf_state_input {
    char watcher_id[SF_MAX_LABEL_BYTES];
    int state_id;
    int prev_state_id;
    char label[SF_MAX_LABEL_BYTES];
    float confidence;
    int changed;
    int triggered;
} sf_state_input;

typedef struct sf_ocr_input {
    char watcher_id[SF_MAX_LABEL_BYTES];
    char text[SF_MAX_OCR_TEXT_BYTES];
    float confidence;
    int changed;
    int triggered;
} sf_ocr_input;

typedef struct sf_frame_observation {
    int64_t timestamp_ms;
    int screen_width;
    int screen_height;
    const sf_detection_input *detections;
    int detection_count;
    const sf_state_input *states;
    int state_count;
    const sf_ocr_input *ocr;
    int ocr_count;
} sf_frame_observation;

/*
 * Bounded, channel-oriented accessibility cue intent returned by a pack's
 * sandboxed Lua rules. All visual highlights are rendered non-touchable;
 * scripts can never emit input or touch events.
 */
typedef struct sf_cue_intent {
    char kind[SF_LUA_MAX_KIND_BYTES];
    char text[SF_LUA_MAX_TEXT_BYTES];
    int direction;          /* 0..8 matching MA_SECTOR_* */
    float pan;              /* [-1, 1] or NaN */
    int haptic;             /* 0=none, 1=light, 2=medium, 3=strong */
    int tone;               /* 0=none, 1=soft, 2=alert, 3=urgent */
    int priority;           /* 0..100 */
    int cooldown_ms;        /* Clamped [250, 60000] */
    int ttl_ms;             /* Clamped [500, 15000] */
    int has_highlight;      /* 0 or 1 */
    sf_rect highlight_rect;
    char highlight_label[SF_MAX_LABEL_BYTES];
} sf_cue_intent;

typedef struct sf_lua_stats {
    int64_t last_elapsed_us;
    size_t memory_bytes;
    size_t peak_memory_bytes;
    int consecutive_faults;
    int tripped;
    char last_error[SF_LUA_MAX_ERROR_BYTES];
} sf_lua_stats;

typedef struct sf_lua_sandbox sf_lua_sandbox;

/* Fill limits with safe production defaults. */
void sf_lua_default_limits(sf_lua_limits *limits);

/*
 * Create a pure sandboxed Lua 5.4 instance and load UTF-8 source text.
 * Rejects Lua binary bytecode chunks. Returns status code (SF_LUA_OK on success)
 * and writes out_sandbox on success.
 */
int sf_lua_sandbox_create(
        const char *source, size_t source_len,
        const sf_lua_limits *limits,
        sf_lua_sandbox **out_sandbox,
        char *err_buf, size_t err_buf_len);

void sf_lua_sandbox_reset(sf_lua_sandbox *sandbox);
void sf_lua_sandbox_destroy(sf_lua_sandbox *sandbox);

/*
 * Evaluate on_frame(obs, state) inside the sandbox.
 * Returns SF_LUA_OK and writes emitted intent count into *out_count.
 */
int sf_lua_sandbox_step(
        sf_lua_sandbox *sandbox,
        const sf_frame_observation *obs,
        sf_cue_intent *out_intents, int capacity,
        int *out_count);

void sf_lua_sandbox_read_stats(const sf_lua_sandbox *sandbox, sf_lua_stats *out_stats);

#ifdef __cplusplus
}
#endif

#endif
