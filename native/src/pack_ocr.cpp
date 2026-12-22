#include "pack_ocr.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <queue>
#include <vector>

namespace {

constexpr int kGW = SF_OCR_GLYPH_W;
constexpr int kGH = SF_OCR_GLYPH_H;
constexpr int kGPix = SF_OCR_GLYPH_PIXELS;

struct BuiltinProto {
    char ch;
    const char *rows[kGH];
};

// Multi-style 12x16 HUD digit prototypes (both clean sans-serif and classic
// game serif styles such as TFT / Jinchanchan / MOBA timers).
const BuiltinProto kBuiltinProtos[] = {
    // --- Sans-serif digits ---
    {'0', {
        "...######...",
        "..########..",
        ".###....###.",
        "###......###",
        "###......###",
        "###......###",
        "###......###",
        "###......###",
        "###......###",
        "###......###",
        "###......###",
        "###......###",
        "###......###",
        ".###....###.",
        "..########..",
        "...######..."
    }},
    {'1', {
        ".....###....",
        "....####....",
        "...#####....",
        "..######....",
        ".###.###....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "..########..",
        "..########.."
    }},
    {'1', {
        ".....####...",
        "...######...",
        "..#######...",
        ".###.####...",
        ".....####...",
        ".....####...",
        ".....####...",
        ".....####...",
        ".....####...",
        ".....####...",
        ".....####...",
        ".....####...",
        ".....####...",
        ".....####...",
        "...########.",
        "..##########"
    }},
    {'1', {
        "....####....",
        "...#####....",
        "..######....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####....",
        "....####...."
    }},
    {'2', {
        "..########..",
        ".##########.",
        "###.....####",
        "###......###",
        ".........###",
        "........###.",
        ".......###..",
        "......###...",
        ".....###....",
        "....###.....",
        "...###......",
        "..###.......",
        ".###........",
        "############",
        "############",
        "############"
    }},
    // Serif '2' (like Jinchanchan's curled top-left serif + flat bottom bar)
    {'2', {
        "..########..",
        ".##########.",
        "####....####",
        "####.....###",
        ".##......###",
        "........###.",
        ".......###..",
        "......###...",
        ".....###....",
        "....###.....",
        "...###......",
        "..###.......",
        ".###.....##.",
        "############",
        "############",
        "############"
    }},
    {'3', {
        ".#########..",
        ".##########.",
        "##......####",
        ".........###",
        "........###.",
        "......####..",
        "....######..",
        "....#######.",
        "........####",
        ".........###",
        ".........###",
        ".........###",
        "###.....####",
        "####...####.",
        ".#########..",
        "..#######..."
    }},
    // Flat-top serif '3' (Jinchanchan stage "3-2" style)
    {'3', {
        ".###########",
        ".###########",
        ".##....####.",
        "......####..",
        ".....####...",
        "....######..",
        "...########.",
        "........####",
        ".........###",
        ".........###",
        ".........###",
        "###......###",
        "####....####",
        ".##########.",
        "..########..",
        "...######..."
    }},
    {'4', {
        ".......###..",
        "......####..",
        ".....#####..",
        "....######..",
        "...###.###..",
        "..###..###..",
        ".###...###..",
        "###....###..",
        "###....###..",
        "############",
        "############",
        ".......###..",
        ".......###..",
        ".......###..",
        ".......###..",
        ".......###.."
    }},
    {'5', {
        ".##########.",
        ".##########.",
        ".###........",
        ".###........",
        ".###........",
        ".#########..",
        ".##########.",
        ".........###",
        ".........###",
        ".........###",
        ".........###",
        "###......###",
        "###.....####",
        ".##########.",
        "..########..",
        "...######..."
    }},
    {'6', {
        "...#######..",
        "..#########.",
        ".###....###.",
        "###.........",
        "###.........",
        "###.######..",
        "###########.",
        "####....####",
        "###......###",
        "###......###",
        "###......###",
        "###......###",
        "###.....####",
        ".##########.",
        "..########..",
        "...######..."
    }},
    {'7', {
        "############",
        "############",
        "##......####",
        "........###.",
        ".......###..",
        ".......###..",
        "......###...",
        ".....###....",
        ".....###....",
        "....###.....",
        "....###.....",
        "...###......",
        "...###......",
        "..###.......",
        "..###.......",
        "..###......."
    }},
    {'8', {
        "..########..",
        ".##########.",
        "###......###",
        "###......###",
        "###......###",
        ".###....###.",
        "..########..",
        "..########..",
        ".###....###.",
        "###......###",
        "###......###",
        "###......###",
        "###......###",
        ".##########.",
        "..########..",
        "...######..."
    }},
    {'9', {
        "..########..",
        ".##########.",
        "###......###",
        "###......###",
        "###......###",
        "###......###",
        "####....####",
        ".###########",
        "..######.###",
        ".........###",
        ".........###",
        "........###.",
        "###....####.",
        ".#########..",
        "..#######...",
        "...#####...."
    }},
    {'/', {
        ".........###",
        "........###.",
        "........###.",
        ".......###..",
        ".......###..",
        "......###...",
        "......###...",
        ".....###....",
        ".....###....",
        "....###.....",
        "....###.....",
        "...###......",
        "...###......",
        "..###.......",
        ".###........",
        "###........."
    }},
};

struct TemplateVec {
    char ch;
    float norm[kGPix];
    bool is_custom;
};

void normalize_patch(const uint8_t *src, float *dst) {
    float mean = 0.0f;
    for (int i = 0; i < kGPix; ++i) mean += static_cast<float>(src[i]);
    mean /= static_cast<float>(kGPix);
    float var = 0.0f;
    for (int i = 0; i < kGPix; ++i) {
        const float d = static_cast<float>(src[i]) - mean;
        dst[i] = d;
        var += d * d;
    }
    const float denom = std::sqrt(var);
    if (denom > 1e-4f) {
        for (int i = 0; i < kGPix; ++i) dst[i] /= denom;
    } else {
        std::memset(dst, 0, sizeof(float) * kGPix);
    }
}

const std::vector<TemplateVec> &builtin_templates() {
    static const std::vector<TemplateVec> table = []() {
        std::vector<TemplateVec> out;
        for (const auto &p : kBuiltinProtos) {
            uint8_t pix[kGPix]{};
            for (int y = 0; y < kGH; ++y) {
                for (int x = 0; x < kGW; ++x) {
                    pix[y * kGW + x] = (p.rows[y][x] == '#') ? 255u : 0u;
                }
            }
            // Slight 3x3 smoothing so hard prototypes match anti-aliased game fonts better.
            uint8_t smooth[kGPix]{};
            for (int y = 0; y < kGH; ++y) {
                for (int x = 0; x < kGW; ++x) {
                    int acc = pix[y * kGW + x] * 4;
                    int wt = 4;
                    const int dx[4] = {-1, 1, 0, 0};
                    const int dy[4] = {0, 0, -1, 1};
                    for (int k = 0; k < 4; ++k) {
                        const int nx = x + dx[k];
                        const int ny = y + dy[k];
                        if (nx >= 0 && nx < kGW && ny >= 0 && ny < kGH) {
                            acc += pix[ny * kGW + nx];
                            wt += 1;
                        }
                    }
                    smooth[y * kGW + x] = static_cast<uint8_t>(acc / wt);
                }
            }
            TemplateVec tv{};
            tv.ch = p.ch;
            tv.is_custom = false;
            normalize_patch(smooth, tv.norm);
            out.push_back(tv);
        }
        return out;
    }();
    return table;
}

struct CompBox {
    int x0, y0, x1, y1;  // inclusive
    int area;
    int label_id;        // >0 for CC label, 0 for split sub-box
};

struct HoleInfo {
    int count = 0;
    bool top_hole = false;
    bool bot_hole = false;
    bool center_hole = false;
};

HoleInfo analyze_holes(const std::vector<uint8_t> &bin, int bw, int bh) {
    HoleInfo info{};
    if (bw < 3 || bh < 4) return info;
    const int pw = bw + 2;
    const int ph = bh + 2;
    std::vector<uint8_t> visited(static_cast<size_t>(pw * ph), 0);

    // Flood fill exterior background (4-connected so diagonal strokes close loops).
    std::queue<int> q;
    q.push(0);
    visited[0] = 1;
    const int dx4[4] = {-1, 1, 0, 0};
    const int dy4[4] = {0, 0, -1, 1};
    while (!q.empty()) {
        const int cur = q.front();
        q.pop();
        const int cx = cur % pw;
        const int cy = cur / pw;
        for (int k = 0; k < 4; ++k) {
            const int nx = cx + dx4[k];
            const int ny = cy + dy4[k];
            if (nx < 0 || nx >= pw || ny < 0 || ny >= ph) continue;
            const int ni = ny * pw + nx;
            if (visited[static_cast<size_t>(ni)]) continue;
            const bool is_fg = (nx >= 1 && nx <= bw && ny >= 1 && ny <= bh)
                    && (bin[static_cast<size_t>((ny - 1) * bw + (nx - 1))] != 0);
            if (!is_fg) {
                visited[static_cast<size_t>(ni)] = 1;
                q.push(ni);
            }
        }
    }

    const int min_hole_area = std::max(2, (bw * bh) / 45);
    for (int y = 0; y < bh; ++y) {
        for (int x = 0; x < bw; ++x) {
            if (bin[static_cast<size_t>(y * bw + x)] != 0) continue;
            const int pi = (y + 1) * pw + (x + 1);
            if (visited[static_cast<size_t>(pi)]) continue;
            // Found an interior hole!
            int area = 0;
            int sum_y = 0;
            int min_hy = bh, max_hy = 0;
            q.push(pi);
            visited[static_cast<size_t>(pi)] = 1;
            while (!q.empty()) {
                const int cur = q.front();
                q.pop();
                const int cx = cur % pw;
                const int cy = cur / pw;
                const int gy = cy - 1;
                area++;
                sum_y += gy;
                min_hy = std::min(min_hy, gy);
                max_hy = std::max(max_hy, gy);
                for (int k = 0; k < 4; ++k) {
                    const int nx = cx + dx4[k];
                    const int ny = cy + dy4[k];
                    if (nx < 1 || nx > bw || ny < 1 || ny > bh) continue;
                    const int ni = ny * pw + nx;
                    if (visited[static_cast<size_t>(ni)]) continue;
                    if (bin[static_cast<size_t>((ny - 1) * bw + (nx - 1))] == 0) {
                        visited[static_cast<size_t>(ni)] = 1;
                        q.push(ni);
                    }
                }
            }
            if (area >= min_hole_area) {
                info.count++;
                const float cy_norm = (static_cast<float>(sum_y) / static_cast<float>(area)) / static_cast<float>(bh);
                const float h_frac = static_cast<float>(max_hy - min_hy + 1) / static_cast<float>(bh);
                if (h_frac >= 0.48f && cy_norm >= 0.38f && cy_norm <= 0.62f) {
                    info.center_hole = true;
                }
                if (cy_norm < 0.48f) info.top_hole = true;
                if (cy_norm > 0.52f) info.bot_hole = true;
            }
        }
    }
    return info;
}

bool rect_to_pixels(sf_rect roi, int width, int height, int &x0, int &y0, int &x1, int &y1) {
    if (!std::isfinite(roi.x) || !std::isfinite(roi.y) ||
        !std::isfinite(roi.w) || !std::isfinite(roi.h) ||
        roi.w <= 0.0f || roi.h <= 0.0f || width <= 0 || height <= 0) {
        return false;
    }
    x0 = std::clamp(static_cast<int>(std::floor(roi.x * width)), 0, width);
    y0 = std::clamp(static_cast<int>(std::floor(roi.y * height)), 0, height);
    x1 = std::clamp(static_cast<int>(std::ceil((roi.x + roi.w) * width)), x0, width);
    y1 = std::clamp(static_cast<int>(std::ceil((roi.y + roi.h) * height)), y0, height);
    return (x1 - x0) >= 4 && (y1 - y0) >= 4;
}

void split_wide_boxes(const std::vector<uint8_t> &fg, int cw, int ch,
                      const std::vector<int> &labels,
                      float dom_h, std::vector<CompBox> &boxes) {
    std::vector<CompBox> out;
    out.reserve(boxes.size() + 4);
    for (const CompBox &b : boxes) {
        const int bw = b.x1 - b.x0 + 1;
        const int bh = b.y1 - b.y0 + 1;
        // Split only if clearly wider than a single digit (e.g. touching "20" or "18").
        if (bh >= 8 && bw > static_cast<int>(std::round(dom_h * 1.18f)) && bw <= static_cast<int>(std::round(dom_h * 3.4f))) {
            const int parts = std::clamp(static_cast<int>(std::round(static_cast<float>(bw) / (dom_h * 0.68f))), 2, 4);
            std::vector<int> col_hist(static_cast<size_t>(bw), 0);
            for (int y = b.y0; y <= b.y1; ++y) {
                for (int x = b.x0; x <= b.x1; ++x) {
                    const int idx = y * cw + x;
                    if (fg[static_cast<size_t>(idx)] && (b.label_id == 0 || labels[static_cast<size_t>(idx)] == b.label_id)) {
                        col_hist[static_cast<size_t>(x - b.x0)]++;
                    }
                }
            }
            int cur_x0 = b.x0;
            for (int p = 1; p < parts; ++p) {
                const int ideal = (bw * p) / parts;
                const int lo = std::max(cur_x0 - b.x0 + 2, ideal - bw / (parts * 2));
                const int hi = std::min(bw - 3, ideal + bw / (parts * 2));
                int best_c = ideal;
                int best_val = 1 << 30;
                for (int c = lo; c <= hi; ++c) {
                    if (col_hist[static_cast<size_t>(c)] < best_val) {
                        best_val = col_hist[static_cast<size_t>(c)];
                        best_c = c;
                    }
                }
                const int cut_x = b.x0 + best_c;
                if (cut_x > cur_x0 + 1) {
                    out.push_back({cur_x0, b.y0, cut_x - 1, b.y1, (cut_x - cur_x0) * bh, b.label_id});
                    cur_x0 = cut_x;
                }
            }
            if (b.x1 >= cur_x0 + 1) {
                out.push_back({cur_x0, b.y0, b.x1, b.y1, (b.x1 - cur_x0 + 1) * bh, b.label_id});
            }
        } else {
            out.push_back(b);
        }
    }
    boxes.swap(out);
    (void)ch;
}

}  // namespace

extern "C" {

void sf_ocr_default_read_config(sf_ocr_read_config *cfg) {
    if (!cfg) return;
    std::memset(cfg, 0, sizeof(*cfg));
    cfg->roi = {0.0f, 0.0f, 1.0f, 1.0f};
    cfg->mode = SF_OCR_MODE_BRIGHT_HUD;
    cfg->allow_dash = 1;
    cfg->allow_symbols = 0;
    cfg->max_chroma = 78;
    cfg->min_luma = 135;
    cfg->min_confidence = 0.42f;
}

int sf_ocr_read_hud(
        const uint8_t *rgba, int width, int height, int row_stride,
        const sf_ocr_read_config *cfg,
        const sf_ocr_glyph_template *custom_templates,
        int custom_template_count,
        sf_ocr_read_result *out_result) {
    if (!rgba || !cfg || !out_result || width <= 0 || height <= 0 || row_stride < width * 4) {
        return 0;
    }
    std::memset(out_result, 0, sizeof(*out_result));

    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (!rect_to_pixels(cfg->roi, width, height, x0, y0, x1, y1)) {
        return 0;
    }
    const int src_w = x1 - x0;
    const int src_h = y1 - y0;

    // Cap working crop size to keep runtime < 0.5 ms even on 4K displays.
    const int step = std::max(1, std::max((src_w + 319) / 320, (src_h + 159) / 160));
    const int cw = std::max(4, src_w / step);
    const int ch = std::max(4, src_h / step);
    const int max_chroma = cfg->max_chroma > 0 ? cfg->max_chroma : 78;
    const int min_luma = cfg->min_luma > 0 ? cfg->min_luma : 135;
    const float min_conf = (cfg->min_confidence > 0.0f && cfg->min_confidence < 1.0f)
            ? cfg->min_confidence : 0.42f;

    std::vector<uint8_t> luma(static_cast<size_t>(cw * ch));
    std::vector<uint8_t> chroma(static_cast<size_t>(cw * ch));
    std::vector<uint8_t> low_chroma_lumas;
    low_chroma_lumas.reserve(static_cast<size_t>(cw * ch));

    for (int y = 0; y < ch; ++y) {
        const uint8_t *row = rgba + static_cast<size_t>(y0 + y * step) * static_cast<size_t>(row_stride);
        for (int x = 0; x < cw; ++x) {
            const uint8_t *p = row + static_cast<size_t>(x0 + x * step) * 4u;
            const int r = p[0], g = p[1], b = p[2];
            const uint8_t yv = static_cast<uint8_t>((77 * r + 150 * g + 29 * b) >> 8);
            const uint8_t cv = static_cast<uint8_t>(std::max({r, g, b}) - std::min({r, g, b}));
            const size_t idx = static_cast<size_t>(y * cw + x);
            luma[idx] = yv;
            chroma[idx] = cv;
            if (cfg->mode == SF_OCR_MODE_BRIGHT_ANY || cv <= max_chroma) {
                low_chroma_lumas.push_back(yv);
            }
        }
    }

    if (low_chroma_lumas.size() < 16) return 1;
    std::sort(low_chroma_lumas.begin(), low_chroma_lumas.end());
    const int bg_luma = low_chroma_lumas[low_chroma_lumas.size() / 4];
    const int peak_luma = low_chroma_lumas[(low_chroma_lumas.size() * 98) / 100];
    const int low_luma = low_chroma_lumas[(low_chroma_lumas.size() * 2) / 100];

    std::vector<uint8_t> fg(static_cast<size_t>(cw * ch), 0);
    if (cfg->mode == SF_OCR_MODE_DARK_ON_LIGHT) {
        if (peak_luma - low_luma < 45) return 1;
        const int thresh = low_luma + static_cast<int>(0.45f * static_cast<float>(peak_luma - low_luma));
        for (size_t i = 0; i < fg.size(); ++i) {
            if (luma[i] <= thresh && chroma[i] <= max_chroma) fg[i] = 1;
        }
    } else {
        if (peak_luma < min_luma || peak_luma - bg_luma < 45) return 1;
        const int thresh = std::max(min_luma, bg_luma + static_cast<int>(0.48f * static_cast<float>(peak_luma - bg_luma)));
        for (size_t i = 0; i < fg.size(); ++i) {
            const bool chroma_ok = (cfg->mode == SF_OCR_MODE_BRIGHT_ANY) || (chroma[i] <= max_chroma);
            if (luma[i] >= thresh && chroma_ok) fg[i] = 1;
        }
    }

    // 8-connected component labeling.
    std::vector<int> labels(static_cast<size_t>(cw * ch), 0);
    std::vector<CompBox> raw_boxes;
    int next_label = 0;
    std::queue<int> q;
    for (int y = 0; y < ch; ++y) {
        for (int x = 0; x < cw; ++x) {
            const int start = y * cw + x;
            if (!fg[static_cast<size_t>(start)] || labels[static_cast<size_t>(start)] != 0) continue;
            next_label++;
            labels[static_cast<size_t>(start)] = next_label;
            q.push(start);
            CompBox box{x, y, x, y, 0, next_label};
            while (!q.empty()) {
                const int cur = q.front();
                q.pop();
                const int cx = cur % cw;
                const int cy = cur / cw;
                box.area++;
                box.x0 = std::min(box.x0, cx);
                box.y0 = std::min(box.y0, cy);
                box.x1 = std::max(box.x1, cx);
                box.y1 = std::max(box.y1, cy);
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        const int nx = cx + dx;
                        const int ny = cy + dy;
                        if (nx < 0 || nx >= cw || ny < 0 || ny >= ch) continue;
                        const int ni = ny * cw + nx;
                        if (fg[static_cast<size_t>(ni)] && labels[static_cast<size_t>(ni)] == 0) {
                            labels[static_cast<size_t>(ni)] = next_label;
                            q.push(ni);
                        }
                    }
                }
            }
            const int bw = box.x1 - box.x0 + 1;
            const int bh = box.y1 - box.y0 + 1;
            if (box.area >= 4 && !(bw > cw * 9 / 10 && bh > ch * 9 / 10)) {
                raw_boxes.push_back(box);
            }
        }
    }
    if (raw_boxes.empty()) return 1;

    // Find dominant digit line height & vertical center from tall character candidates.
    std::vector<int> tall_heights;
    std::vector<float> tall_centers;
    const int min_char_h = std::max(6, static_cast<int>(std::round(ch * 0.25f)));
    for (const CompBox &b : raw_boxes) {
        const int bw = b.x1 - b.x0 + 1;
        const int bh = b.y1 - b.y0 + 1;
        const float aspect = static_cast<float>(bw) / static_cast<float>(bh);
        if (bh >= min_char_h && bh <= ch && aspect >= 0.14f && aspect <= 2.6f && b.area >= bh) {
            tall_heights.push_back(bh);
            tall_centers.push_back(0.5f * static_cast<float>(b.y0 + b.y1));
        }
    }
    if (tall_heights.empty()) return 1;
    std::sort(tall_heights.begin(), tall_heights.end());
    std::sort(tall_centers.begin(), tall_centers.end());
    const float dom_h = static_cast<float>(tall_heights[tall_heights.size() / 2]);
    const float dom_cy = tall_centers[tall_centers.size() / 2];

    std::vector<CompBox> kept;
    for (const CompBox &b : raw_boxes) {
        const int bw = b.x1 - b.x0 + 1;
        const int bh = b.y1 - b.y0 + 1;
        const float cy = 0.5f * static_cast<float>(b.y0 + b.y1);
        const float aspect = static_cast<float>(bw) / static_cast<float>(bh);
        // Reject clipped slivers of neighboring icons touching the left/right ROI edges.
        if ((b.x0 == 0 || b.x1 == cw - 1) && bw < static_cast<int>(std::round(dom_h * 0.34f))) {
            continue;
        }
        const bool vertical_aligned = std::fabs(cy - dom_cy) <= dom_h * 0.36f;
        const bool is_digit_sized = (bh >= dom_h * 0.62f && bh <= dom_h * 1.38f && aspect >= 0.14f && aspect <= 3.2f);
        const bool is_dash = cfg->allow_dash &&
                (bh >= 2 && bh <= dom_h * 0.38f && bw >= dom_h * 0.18f && bw <= dom_h * 0.85f &&
                 aspect >= 1.35f && std::fabs(cy - dom_cy) <= dom_h * 0.28f);
        if (vertical_aligned && (is_digit_sized || is_dash)) {
            kept.push_back(b);
        }
    }
    if (kept.empty()) return 1;

    split_wide_boxes(fg, cw, ch, labels, dom_h, kept);
    std::sort(kept.begin(), kept.end(), [](const CompBox &a, const CompBox &b) {
        return a.x0 < b.x0;
    });

    // Build custom templates list if provided.
    std::vector<TemplateVec> customs;
    if (custom_templates && custom_template_count > 0) {
        const int n = std::min(custom_template_count, SF_OCR_MAX_CUSTOM_TEMPLATES);
        customs.reserve(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            TemplateVec tv{};
            tv.ch = custom_templates[i].ch;
            tv.is_custom = true;
            normalize_patch(custom_templates[i].pixels, tv.norm);
            customs.push_back(tv);
        }
    }

    const auto &builtins = builtin_templates();
    char out_buf[SF_MAX_OCR_TEXT_BYTES]{};
    int out_len = 0;
    float conf_sum = 0.0f;

    for (const CompBox &b : kept) {
        if (out_len + 1 >= SF_MAX_OCR_TEXT_BYTES) break;
        const int bw = b.x1 - b.x0 + 1;
        const int bh = b.y1 - b.y0 + 1;
        const float aspect = static_cast<float>(bw) / static_cast<float>(bh);

        // Fast-path hyphen '-'.
        if (cfg->allow_dash && bh <= dom_h * 0.38f && aspect >= 1.35f) {
            out_buf[out_len++] = '-';
            conf_sum += 0.88f;
            continue;
        }

        // Extract tight binary bitmap (for hole topology) & soft 12x16 patch (for ZNCC).
        std::vector<uint8_t> bin(static_cast<size_t>(bw * bh), 0);
        for (int y = 0; y < bh; ++y) {
            for (int x = 0; x < bw; ++x) {
                const int idx = (b.y0 + y) * cw + (b.x0 + x);
                if (fg[static_cast<size_t>(idx)] &&
                    (b.label_id == 0 || labels[static_cast<size_t>(idx)] == b.label_id)) {
                    bin[static_cast<size_t>(y * bw + x)] = 1;
                }
            }
        }
        const HoleInfo holes = analyze_holes(bin, bw, bh);

        // Resample component luma into 12x16 patch (aspect-preserving for very narrow '1').
        uint8_t patch[kGPix]{};
        const bool narrow = aspect < 0.44f;
        const int draw_w = narrow ? std::max(4, static_cast<int>(std::round(static_cast<float>(kGH) * aspect))) : kGW;
        const int pad_l = (kGW - draw_w) / 2;
        for (int py = 0; py < kGH; ++py) {
            const float sy = (bh > 1) ? (static_cast<float>(py) * static_cast<float>(bh - 1) / static_cast<float>(kGH - 1)) : 0.0f;
            const int iy = std::clamp(static_cast<int>(std::lround(sy)), 0, bh - 1);
            for (int px = 0; px < draw_w; ++px) {
                const float sx = (bw > 1 && draw_w > 1)
                        ? (static_cast<float>(px) * static_cast<float>(bw - 1) / static_cast<float>(draw_w - 1))
                        : 0.0f;
                const int ix = std::clamp(static_cast<int>(std::lround(sx)), 0, bw - 1);
                const uint8_t on = bin[static_cast<size_t>(iy * bw + ix)];
                const uint8_t lv = luma[static_cast<size_t>((b.y0 + iy) * cw + (b.x0 + ix))];
                patch[py * kGW + pad_l + px] = on ? lv : 0u;
            }
        }

        float norm_vec[kGPix]{};
        normalize_patch(patch, norm_vec);

        auto score_list = [&](const std::vector<TemplateVec> &list, char &best_c, float &best_s) {
            for (const TemplateVec &tv : list) {
                if (tv.ch == '/' && !cfg->allow_symbols) continue;
                if (tv.ch == ':' && !cfg->allow_symbols) continue;
                float dot = 0.0f;
                for (int i = 0; i < kGPix; ++i) dot += norm_vec[i] * tv.norm[i];
                float score = 0.5f * (dot + 1.0f);  // [0, 1]

                // Topological hole & aspect ratio priors (font-invariant!).
                if (!tv.is_custom) {
                    if (holes.count >= 2 && holes.top_hole && holes.bot_hole) {
                        score += (tv.ch == '8') ? 0.22f : -0.14f;
                    } else if (holes.count == 1 && holes.center_hole) {
                        if (tv.ch == '0') score += 0.16f;
                        else if (tv.ch == '4') score += 0.04f;
                        else if (tv.ch == '8' || tv.ch == '1' || tv.ch == '2' || tv.ch == '3' || tv.ch == '5' || tv.ch == '7') score -= 0.14f;
                    } else if (holes.count == 1 && holes.bot_hole && !holes.top_hole) {
                        if (tv.ch == '6') score += 0.18f;
                        else if (tv.ch == '9' || tv.ch == '0') score -= 0.10f;
                    } else if (holes.count == 1 && holes.top_hole && !holes.bot_hole) {
                        if (tv.ch == '9') score += 0.18f;
                        else if (tv.ch == '6') score -= 0.10f;
                    } else if (holes.count == 0) {
                        if (tv.ch == '0' || tv.ch == '8') score -= 0.16f;
                    }
                    if (aspect < 0.56f && holes.count == 0) {
                        // Distinguish serif '1' (narrow middle stem) from '4' (wide horizontal bar).
                        int mid_fill = 0;
                        for (int py = 8; py <= 11; ++py) {
                            for (int px = 0; px < kGW; ++px) {
                                if (patch[py * kGW + px] > 64) mid_fill++;
                            }
                        }
                        if (aspect < 0.46f || mid_fill <= 20) {
                            if (tv.ch == '1') score += 0.22f;
                            else score -= 0.12f;
                        }
                    } else if (aspect > 0.60f && tv.ch == '1') {
                        score -= 0.15f;
                    }
                } else {
                    score += 0.08f;  // Favor pack-calibrated custom templates when close.
                }

                score = std::clamp(score, 0.0f, 1.0f);
                if (score > best_s) {
                    best_s = score;
                    best_c = tv.ch;
                }
            }
        };

        char best_ch = '\0';
        float best_score = 0.0f;
        score_list(builtins, best_ch, best_score);
        if (!customs.empty()) score_list(customs, best_ch, best_score);

        if (best_ch != '\0' && best_score >= min_conf) {
            out_buf[out_len++] = best_ch;
            conf_sum += best_score;
        }
    }

    out_buf[out_len] = '\0';
    std::memcpy(out_result->text, out_buf, static_cast<size_t>(out_len + 1));
    out_result->glyph_count = out_len;
    out_result->confidence = out_len > 0 ? (conf_sum / static_cast<float>(out_len)) : 0.0f;
    return 1;
}

}  // extern "C"
