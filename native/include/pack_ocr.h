#ifndef SENSEFIELD_PACK_OCR_H
#define SENSEFIELD_PACK_OCR_H

#include "pack_primitives.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SF_OCR_GLYPH_W 12
#define SF_OCR_GLYPH_H 16
#define SF_OCR_GLYPH_PIXELS (SF_OCR_GLYPH_W * SF_OCR_GLYPH_H)
#define SF_OCR_MAX_CUSTOM_TEMPLATES 64

enum sf_ocr_polarity_mode {
    SF_OCR_MODE_BRIGHT_HUD = 0,     /* Bright white/cream HUD text on dark bg; rejects vivid colored icons */
    SF_OCR_MODE_DARK_ON_LIGHT = 1,  /* Dark text on light button/panel */
    SF_OCR_MODE_BRIGHT_ANY = 2      /* Bright text of any color (including vivid gold/amber digits) */
};

typedef struct sf_ocr_glyph_template {
    char ch;
    uint8_t pixels[SF_OCR_GLYPH_PIXELS]; /* 12x16 grayscale [0..255] */
} sf_ocr_glyph_template;

typedef struct sf_ocr_read_config {
    sf_rect roi;
    int mode;                /* sf_ocr_polarity_mode */
    int allow_dash;          /* 1 to recognize '-' (e.g., "3-2"), 0 for digits only */
    int allow_symbols;       /* 1 to recognize ':' and '/' */
    int max_chroma;          /* Max RGB channel spread for SF_OCR_MODE_BRIGHT_HUD (default 78) */
    int min_luma;            /* Minimum foreground luma (default 135) */
    float min_confidence;    /* Minimum per-glyph confidence [0..1] (default 0.42) */
} sf_ocr_read_config;

typedef struct sf_ocr_read_result {
    char text[SF_MAX_OCR_TEXT_BYTES];
    float confidence;
    int glyph_count;
} sf_ocr_read_result;

void sf_ocr_default_read_config(sf_ocr_read_config *cfg);

/*
 * Fast, zero-weight on-device HUD digit & symbol recognizer.
 * Runs directly on an RGBA screen capture plane inside cfg->roi.
 * Optionally uses pack-calibrated 12x16 glyph templates in addition to
 * built-in multi-font (sans-serif + serif) HUD prototypes and topological
 * hole features. Returns 1 on valid input (even if 0 glyphs found), 0 on error.
 */
int sf_ocr_read_hud(
        const uint8_t *rgba, int width, int height, int row_stride,
        const sf_ocr_read_config *cfg,
        const sf_ocr_glyph_template *custom_templates,
        int custom_template_count,
        sf_ocr_read_result *out_result);

#ifdef __cplusplus
}
#endif

#endif
