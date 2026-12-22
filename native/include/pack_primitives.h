#ifndef SENSEFIELD_PACK_PRIMITIVES_H
#define SENSEFIELD_PACK_PRIMITIVES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SF_PACK_API_VERSION 1
#define SF_MAX_LABEL_BYTES 48
#define SF_MAX_OCR_TEXT_BYTES 128

typedef struct sf_rect {
    float x;
    float y;
    float w;
    float h;
} sf_rect;

/*
 * Compact 8x8 luma + 4x4 Cb/Cr chroma + 64-bit dHash ROI descriptor.
 * Matches the browser Web Studio descriptor format bit-for-bit so templates
 * compiled in-browser run identically on Android CPU without GPU cost.
 */
typedef struct sf_roi_descriptor {
    uint64_t dhash;
    uint8_t luma[64];
    uint8_t chroma[32];
    /* Bitmask of active cells in the 8x8 luma grid; 0 means all 64 cells active. */
    uint64_t active_mask;
} sf_roi_descriptor;

typedef struct sf_state_template {
    int state_id;
    char label[SF_MAX_LABEL_BYTES];
    sf_roi_descriptor descriptor;
} sf_state_template;

enum sf_state_trigger_mode {
    SF_STATE_TRIGGER_ON_CHANGE = 0,
    SF_STATE_TRIGGER_ON_ENTER = 1,
    SF_STATE_TRIGGER_WHILE_ACTIVE = 2
};

typedef struct sf_state_watcher_config {
    sf_rect roi;
    int max_dhash_distance;
    float max_luma_mae;
    float max_chroma_mae;
    float min_margin;
    int confirm_frames;
    int64_t cooldown_ms;
    int trigger_mode;
} sf_state_watcher_config;

typedef struct sf_state_observation {
    int state_id;
    int prev_state_id;
    char label[SF_MAX_LABEL_BYTES];
    float confidence;
    int changed;
    int triggered;
    int64_t timestamp_ms;
} sf_state_observation;

typedef struct sf_state_watcher sf_state_watcher;

/* Extract compact descriptor from an RGBA frame buffer. Returns 1 on success. */
int sf_extract_roi_descriptor(
        const uint8_t *rgba, int width, int height, int row_stride,
        sf_rect roi, sf_roi_descriptor *out_desc);

/* Compute 8-sector direction (1..8, 0=none) and stereo pan [-1, 1]. */
void sf_sector_from_points(
        float origin_x, float origin_y,
        float target_x, float target_y,
        float min_radius,
        int *out_sector, float *out_pan);

sf_state_watcher *sf_state_watcher_create(
        const sf_state_watcher_config *config,
        const sf_state_template *templates,
        int template_count);
void sf_state_watcher_reset(sf_state_watcher *watcher);
void sf_state_watcher_destroy(sf_state_watcher *watcher);
int sf_state_watcher_step(
        sf_state_watcher *watcher,
        const uint8_t *rgba, int width, int height, int row_stride,
        int64_t now_ms, sf_state_observation *out_obs);

/*
 * Pixel-change & interval gate for on-device lightweight ROI OCR.
 * Prevents overheating on mid/low-end phones by running OCR only when the
 * cropped text ROI changes meaningfully and after min_interval_ms.
 */
typedef struct sf_ocr_gate_config {
    sf_rect roi;
    int64_t min_interval_ms;
    int min_dhash_diff;
    float min_luma_delta;
    int confirm_frames;
    int64_t cooldown_ms;
} sf_ocr_gate_config;

typedef struct sf_ocr_observation {
    char text[SF_MAX_OCR_TEXT_BYTES];
    float confidence;
    int changed;
    int triggered;
    int64_t timestamp_ms;
} sf_ocr_observation;

typedef struct sf_ocr_gate sf_ocr_gate;

sf_ocr_gate *sf_ocr_gate_create(const sf_ocr_gate_config *config);
void sf_ocr_gate_reset(sf_ocr_gate *gate);
void sf_ocr_gate_destroy(sf_ocr_gate *gate);

/* Returns 1 if OCR should be invoked on this frame, 0 if skipped. */
int sf_ocr_gate_should_run(
        sf_ocr_gate *gate,
        const uint8_t *rgba, int width, int height, int row_stride,
        int64_t now_ms);

/* Submit OCR text output for stability confirmation & cooldown gating. */
int sf_ocr_gate_submit_text(
        sf_ocr_gate *gate,
        const char *text, float confidence, int64_t now_ms,
        sf_ocr_observation *out_obs);

#ifdef __cplusplus
}
#endif

#endif
