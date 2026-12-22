#include "pack_primitives.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <vector>

namespace {

constexpr float kPi = 3.14159265358979323846f;

bool valid_rect(sf_rect rect) {
    return std::isfinite(rect.x) && std::isfinite(rect.y) &&
           std::isfinite(rect.w) && std::isfinite(rect.h) &&
           rect.x >= 0.0f && rect.y >= 0.0f &&
           rect.w > 0.0f && rect.h > 0.0f &&
           rect.x + rect.w <= 1.001f && rect.y + rect.h <= 1.001f;
}

uint8_t pixel_luma(const uint8_t *pixel) {
    return static_cast<uint8_t>((77 * int(pixel[0]) + 150 * int(pixel[1]) + 29 * int(pixel[2])) >> 8);
}

const uint8_t *sample_rgba(
        const uint8_t *rgba, int width, int height, int stride,
        sf_rect roi, int gx, int gy, int grid_w, int grid_h) {
    const int x0 = std::clamp(static_cast<int>(std::floor(roi.x * width)), 0, width - 1);
    const int y0 = std::clamp(static_cast<int>(std::floor(roi.y * height)), 0, height - 1);
    const int x1 = std::clamp(static_cast<int>(std::ceil((roi.x + roi.w) * width)), x0 + 1, width);
    const int y1 = std::clamp(static_cast<int>(std::ceil((roi.y + roi.h) * height)), y0 + 1, height);
    const int x = std::clamp(x0 + (2 * gx + 1) * (x1 - x0) / (2 * grid_w), x0, x1 - 1);
    const int y = std::clamp(y0 + (2 * gy + 1) * (y1 - y0) / (2 * grid_h), y0, y1 - 1);
    return rgba + static_cast<size_t>(y) * static_cast<size_t>(stride) + static_cast<size_t>(x) * 4u;
}

int popcount64(uint64_t value) {
    int count = 0;
    while (value) {
        value &= (value - 1u);
        ++count;
    }
    return count;
}

float masked_luma_mae(const uint8_t a[64], const uint8_t b[64], uint64_t mask) {
    if (mask == 0u) mask = ~uint64_t{0};
    int total = 0;
    int count = 0;
    for (int i = 0; i < 64; ++i) {
        if ((mask & (uint64_t{1} << i)) == 0u) continue;
        total += std::abs(int(a[i]) - int(b[i]));
        ++count;
    }
    if (count == 0) return 1.0f;
    return static_cast<float>(total) / (static_cast<float>(count) * 255.0f);
}

float chroma_mae(const uint8_t a[32], const uint8_t b[32]) {
    int total = 0;
    for (int i = 0; i < 32; ++i) {
        total += std::abs(int(a[i]) - int(b[i]));
    }
    return static_cast<float>(total) / (32.0f * 255.0f);
}

void copy_cstr(char *dst, size_t capacity, const char *src) {
    if (!dst || capacity == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = 0;
    while (len + 1 < capacity && src[len] != '\0') {
        unsigned char c = static_cast<unsigned char>(src[len]);
        dst[len] = (c < 0x20u && c != '\t') ? ' ' : static_cast<char>(c);
        ++len;
    }
    dst[len] = '\0';
}

}  // namespace

extern "C" int sf_extract_roi_descriptor(
        const uint8_t *rgba, int width, int height, int row_stride,
        sf_rect roi, sf_roi_descriptor *out_desc) {
    if (!rgba || !out_desc || width <= 0 || height <= 0 || row_stride < width * 4 || !valid_rect(roi)) {
        return 0;
    }
    std::memset(out_desc, 0, sizeof(*out_desc));
    std::array<int, 64> raw_luma{};
    int mean = 0;
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            int val = pixel_luma(sample_rgba(rgba, width, height, row_stride, roi, x, y, 8, 8));
            raw_luma[static_cast<size_t>(y * 8 + x)] = val;
            mean += val;
        }
    }
    mean /= 64;
    for (size_t i = 0; i < 64; ++i) {
        out_desc->luma[i] = static_cast<uint8_t>(std::clamp(raw_luma[i] - mean + 128, 0, 255));
    }
    uint64_t hash = 0;
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            int left = pixel_luma(sample_rgba(rgba, width, height, row_stride, roi, x, y, 9, 8));
            int right = pixel_luma(sample_rgba(rgba, width, height, row_stride, roi, x + 1, y, 9, 8));
            if (left < right) hash |= uint64_t{1} << (y * 8 + x);
        }
    }
    out_desc->dhash = hash;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const uint8_t *p = sample_rgba(rgba, width, height, row_stride, roi, x, y, 4, 4);
            const int r = p[0], g = p[1], b = p[2];
            const int cb = std::clamp(128 + ((-43 * r - 85 * g + 128 * b) >> 8), 0, 255);
            const int cr = std::clamp(128 + ((128 * r - 107 * g - 21 * b) >> 8), 0, 255);
            const size_t idx = static_cast<size_t>(y * 4 + x) * 2u;
            out_desc->chroma[idx] = static_cast<uint8_t>(cb);
            out_desc->chroma[idx + 1] = static_cast<uint8_t>(cr);
        }
    }
    out_desc->active_mask = 0u;
    return 1;
}

extern "C" void sf_sector_from_points(
        float origin_x, float origin_y,
        float target_x, float target_y,
        float min_radius,
        int *out_sector, float *out_pan) {
    if (out_sector) *out_sector = 0;
    if (out_pan) *out_pan = 0.0f;
    if (!std::isfinite(origin_x) || !std::isfinite(origin_y) ||
        !std::isfinite(target_x) || !std::isfinite(target_y)) {
        return;
    }
    const float dx = target_x - origin_x;
    const float dy = origin_y - target_y;  /* Screen up is positive Y */
    const float dist = std::hypot(dx, dy);
    if (!std::isfinite(dist) || dist < std::max(0.0f, min_radius) || dist <= 1e-6f) {
        return;
    }
    float deg = std::atan2(dy, dx) * (180.0f / kPi);
    if (deg < 0.0f) deg += 360.0f;
    /* Sector 1 = Right (0 deg), 2 = Up-Right (45), ..., 8 = Down-Right (315) */
    const int sector = (static_cast<int>(std::floor((deg + 22.5f) / 45.0f)) % 8) + 1;
    const float center_rad = static_cast<float>(sector - 1) * (kPi / 4.0f);
    if (out_sector) *out_sector = sector;
    if (out_pan) *out_pan = std::clamp(std::cos(center_rad), -1.0f, 1.0f);
}

struct sf_state_watcher {
    sf_state_watcher_config config{};
    std::vector<sf_state_template> templates;
    int confirmed_state = 0;
    char confirmed_label[SF_MAX_LABEL_BYTES]{};
    int candidate_state = 0;
    int candidate_streak = 0;
    int64_t last_trigger_ms = -1;
};

extern "C" sf_state_watcher *sf_state_watcher_create(
        const sf_state_watcher_config *config,
        const sf_state_template *templates,
        int template_count) {
    if (!config || !templates || template_count < 1 || template_count > 64) return nullptr;
    if (!valid_rect(config->roi)) return nullptr;
    if (config->max_dhash_distance < 0 || config->max_dhash_distance > 64) return nullptr;
    if (!std::isfinite(config->max_luma_mae) || config->max_luma_mae < 0.0f || config->max_luma_mae > 1.0f) return nullptr;
    if (!std::isfinite(config->max_chroma_mae) || config->max_chroma_mae < 0.0f || config->max_chroma_mae > 1.0f) return nullptr;
    if (!std::isfinite(config->min_margin) || config->min_margin < 0.0f || config->min_margin > 1.0f) return nullptr;
    if (config->confirm_frames < 1 || config->confirm_frames > 30) return nullptr;
    if (config->cooldown_ms < 0 || config->cooldown_ms > 600000) return nullptr;
    if (config->trigger_mode < SF_STATE_TRIGGER_ON_CHANGE ||
        config->trigger_mode > SF_STATE_TRIGGER_WHILE_ACTIVE) return nullptr;

    auto *watcher = new (std::nothrow) sf_state_watcher;
    if (!watcher) return nullptr;
    watcher->config = *config;
    watcher->templates.reserve(static_cast<size_t>(template_count));
    for (int i = 0; i < template_count; ++i) {
        if (templates[i].state_id <= 0) {
            delete watcher;
            return nullptr;
        }
        sf_state_template entry = templates[i];
        entry.label[SF_MAX_LABEL_BYTES - 1] = '\0';
        watcher->templates.push_back(entry);
    }
    return watcher;
}

extern "C" void sf_state_watcher_reset(sf_state_watcher *watcher) {
    if (!watcher) return;
    watcher->confirmed_state = 0;
    watcher->confirmed_label[0] = '\0';
    watcher->candidate_state = 0;
    watcher->candidate_streak = 0;
    watcher->last_trigger_ms = -1;
}

extern "C" void sf_state_watcher_destroy(sf_state_watcher *watcher) {
    delete watcher;
}

extern "C" int sf_state_watcher_step(
        sf_state_watcher *watcher,
        const uint8_t *rgba, int width, int height, int row_stride,
        int64_t now_ms, sf_state_observation *out_obs) {
    if (!watcher || !out_obs) return 0;
    std::memset(out_obs, 0, sizeof(*out_obs));
    out_obs->timestamp_ms = now_ms;
    out_obs->prev_state_id = watcher->confirmed_state;

    sf_roi_descriptor sample{};
    if (!sf_extract_roi_descriptor(rgba, width, height, row_stride, watcher->config.roi, &sample)) {
        return 0;
    }

    float best_dist = std::numeric_limits<float>::infinity();
    float second_state_dist = std::numeric_limits<float>::infinity();
    int best_state = 0;
    const char *best_label = "";

    /* Find best distance per state so multi-sample states don't compete against themselves. */
    struct StateScore {
        int state_id;
        float dist;
        const char *label;
    };
    std::vector<StateScore> per_state;
    for (const auto &tpl : watcher->templates) {
        const int dhash_dist = popcount64(sample.dhash ^ tpl.descriptor.dhash);
        if (dhash_dist > watcher->config.max_dhash_distance) continue;
        const float luma_err = masked_luma_mae(sample.luma, tpl.descriptor.luma, tpl.descriptor.active_mask);
        if (luma_err > watcher->config.max_luma_mae) continue;
        const float chroma_err = chroma_mae(sample.chroma, tpl.descriptor.chroma);
        if (chroma_err > watcher->config.max_chroma_mae) continue;

        const float score = 0.55f * luma_err + 0.30f * chroma_err +
                            0.15f * (static_cast<float>(dhash_dist) / 64.0f);
        bool updated = false;
        for (auto &entry : per_state) {
            if (entry.state_id == tpl.state_id) {
                if (score < entry.dist) {
                    entry.dist = score;
                    entry.label = tpl.label;
                }
                updated = true;
                break;
            }
        }
        if (!updated) {
            per_state.push_back({tpl.state_id, score, tpl.label});
        }
    }

    for (const auto &entry : per_state) {
        if (entry.dist < best_dist) {
            second_state_dist = best_dist;
            best_dist = entry.dist;
            best_state = entry.state_id;
            best_label = entry.label;
        } else if (entry.dist < second_state_dist) {
            second_state_dist = entry.dist;
        }
    }

    int raw_state = 0;
    float confidence = 0.0f;
    if (best_state > 0) {
        const bool margin_ok = !std::isfinite(second_state_dist) ||
                               (second_state_dist - best_dist) >= watcher->config.min_margin;
        if (margin_ok) {
            raw_state = best_state;
            confidence = std::clamp(1.0f - best_dist, 0.0f, 1.0f);
        }
    }

    if (raw_state == watcher->candidate_state) {
        watcher->candidate_streak = std::min(watcher->candidate_streak + 1, 1000);
    } else {
        watcher->candidate_state = raw_state;
        watcher->candidate_streak = 1;
    }

    int changed = 0;
    if (watcher->candidate_streak >= watcher->config.confirm_frames &&
        watcher->candidate_state != watcher->confirmed_state) {
        watcher->confirmed_state = watcher->candidate_state;
        copy_cstr(watcher->confirmed_label, sizeof(watcher->confirmed_label),
                  raw_state > 0 ? best_label : "");
        changed = 1;
    }

    const bool cooldown_ok = watcher->last_trigger_ms < 0 ||
                             (now_ms - watcher->last_trigger_ms) >= watcher->config.cooldown_ms;
    int triggered = 0;
    if (cooldown_ok) {
        if (watcher->config.trigger_mode == SF_STATE_TRIGGER_ON_CHANGE && changed) {
            triggered = 1;
        } else if (watcher->config.trigger_mode == SF_STATE_TRIGGER_ON_ENTER &&
                   changed && watcher->confirmed_state > 0) {
            triggered = 1;
        } else if (watcher->config.trigger_mode == SF_STATE_TRIGGER_WHILE_ACTIVE &&
                   watcher->confirmed_state > 0) {
            triggered = 1;
        }
    }
    if (triggered) {
        watcher->last_trigger_ms = now_ms;
    }

    out_obs->state_id = watcher->confirmed_state;
    copy_cstr(out_obs->label, sizeof(out_obs->label), watcher->confirmed_label);
    out_obs->confidence = (watcher->confirmed_state > 0) ? confidence : 0.0f;
    out_obs->changed = changed;
    out_obs->triggered = triggered;
    return 1;
}

struct sf_ocr_gate {
    sf_ocr_gate_config config{};
    bool has_last_sample = false;
    sf_roi_descriptor last_sample{};
    int64_t last_run_ms = -1;
    std::string confirmed_text;
    std::string candidate_text;
    int candidate_streak = 0;
    int64_t last_trigger_ms = -1;
};

extern "C" sf_ocr_gate *sf_ocr_gate_create(const sf_ocr_gate_config *config) {
    if (!config || !valid_rect(config->roi)) return nullptr;
    if (config->min_interval_ms < 0 || config->min_interval_ms > 60000) return nullptr;
    if (config->min_dhash_diff < 0 || config->min_dhash_diff > 64) return nullptr;
    if (!std::isfinite(config->min_luma_delta) || config->min_luma_delta < 0.0f ||
        config->min_luma_delta > 1.0f) return nullptr;
    if (config->confirm_frames < 1 || config->confirm_frames > 10) return nullptr;
    if (config->cooldown_ms < 0 || config->cooldown_ms > 600000) return nullptr;

    auto *gate = new (std::nothrow) sf_ocr_gate;
    if (!gate) return nullptr;
    gate->config = *config;
    return gate;
}

extern "C" void sf_ocr_gate_reset(sf_ocr_gate *gate) {
    if (!gate) return;
    gate->has_last_sample = false;
    gate->last_run_ms = -1;
    gate->confirmed_text.clear();
    gate->candidate_text.clear();
    gate->candidate_streak = 0;
    gate->last_trigger_ms = -1;
}

extern "C" void sf_ocr_gate_destroy(sf_ocr_gate *gate) {
    delete gate;
}

extern "C" int sf_ocr_gate_should_run(
        sf_ocr_gate *gate,
        const uint8_t *rgba, int width, int height, int row_stride,
        int64_t now_ms) {
    if (!gate) return 0;
    if (gate->last_run_ms >= 0 && (now_ms - gate->last_run_ms) < gate->config.min_interval_ms) {
        return 0;
    }
    sf_roi_descriptor sample{};
    if (!sf_extract_roi_descriptor(rgba, width, height, row_stride, gate->config.roi, &sample)) {
        return 0;
    }
    if (!gate->has_last_sample) {
        gate->has_last_sample = true;
        gate->last_sample = sample;
        gate->last_run_ms = now_ms;
        return 1;
    }
    const int dhash_diff = popcount64(sample.dhash ^ gate->last_sample.dhash);
    const float luma_delta = masked_luma_mae(sample.luma, gate->last_sample.luma, 0u);
    const bool awaiting_confirm =
            gate->candidate_streak > 0 &&
            gate->candidate_streak < gate->config.confirm_frames &&
            gate->candidate_text != gate->confirmed_text;
    if (awaiting_confirm || dhash_diff >= gate->config.min_dhash_diff || luma_delta >= gate->config.min_luma_delta) {
        gate->last_sample = sample;
        gate->last_run_ms = now_ms;
        return 1;
    }
    return 0;
}

extern "C" int sf_ocr_gate_submit_text(
        sf_ocr_gate *gate,
        const char *text, float confidence, int64_t now_ms,
        sf_ocr_observation *out_obs) {
    if (!gate || !out_obs) return 0;
    std::memset(out_obs, 0, sizeof(*out_obs));
    out_obs->timestamp_ms = now_ms;
    out_obs->confidence = std::isfinite(confidence) ? std::clamp(confidence, 0.0f, 1.0f) : 0.0f;

    std::string normalized;
    if (text) {
        for (const char *p = text; *p && normalized.size() + 1 < SF_MAX_OCR_TEXT_BYTES; ++p) {
            unsigned char c = static_cast<unsigned char>(*p);
            if (c < 0x20u) {
                if (!normalized.empty() && normalized.back() != ' ') normalized.push_back(' ');
            } else {
                normalized.push_back(static_cast<char>(c));
            }
        }
        while (!normalized.empty() && normalized.back() == ' ') normalized.pop_back();
        size_t start = 0;
        while (start < normalized.size() && normalized[start] == ' ') ++start;
        if (start > 0) normalized.erase(0, start);
    }

    if (normalized == gate->candidate_text) {
        gate->candidate_streak = std::min(gate->candidate_streak + 1, 1000);
    } else {
        gate->candidate_text = normalized;
        gate->candidate_streak = 1;
    }

    int changed = 0;
    if (gate->candidate_streak >= gate->config.confirm_frames &&
        gate->candidate_text != gate->confirmed_text) {
        gate->confirmed_text = gate->candidate_text;
        changed = 1;
    }

    const bool cooldown_ok = gate->last_trigger_ms < 0 ||
                             (now_ms - gate->last_trigger_ms) >= gate->config.cooldown_ms;
    int triggered = (changed && !gate->confirmed_text.empty() && cooldown_ok) ? 1 : 0;
    if (triggered) {
        gate->last_trigger_ms = now_ms;
    }

    copy_cstr(out_obs->text, sizeof(out_obs->text), gate->confirmed_text.c_str());
    out_obs->changed = changed;
    out_obs->triggered = triggered;
    return 1;
}
