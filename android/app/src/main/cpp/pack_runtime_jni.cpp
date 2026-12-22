#include <android/log.h>
#include <jni.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "exact_roi_cache.h"
#include "layer.h"
#include "net.h"
#include "pack_lua_sandbox.h"
#include "pack_ocr.h"
#include "pack_primitives.h"
#include "yolox_contract.h"
#include "yolox_preprocess.h"

namespace {

constexpr const char *kLogTag = "SenseFieldPackJni";

// Custom YOLOX Focus layer shared by exported YOLOX-ncnn models.
class PackYoloV5Focus final : public ncnn::Layer {
public:
    PackYoloV5Focus() { one_blob_only = true; }

    int forward(const ncnn::Mat &bottom_blob, ncnn::Mat &top_blob,
                const ncnn::Option &opt) const override {
        const int width = bottom_blob.w;
        const int height = bottom_blob.h;
        const int channels = bottom_blob.c;
        if (width < 2 || height < 2 || channels < 1) return -100;
        const int ow = width / 2;
        const int oh = height / 2;
        const int oc = channels * 4;
        top_blob.create(ow, oh, oc, 4u, 1, opt.blob_allocator);
        if (top_blob.empty()) return -100;
#pragma omp parallel for num_threads(opt.num_threads)
        for (int out_c = 0; out_c < oc; ++out_c) {
            const int group = out_c / channels;
            const int src_c = out_c % channels;
            const int y_off = group % 2;
            const int x_off = group / 2;
            const float *src = bottom_blob.channel(src_c).row(y_off) + x_off;
            float *dst = top_blob.channel(out_c);
            for (int y = 0; y < oh; ++y) {
                for (int x = 0; x < ow; ++x) {
                    *dst++ = *src;
                    src += 2;
                }
                src += width;
            }
        }
        return 0;
    }
};

DEFINE_LAYER_CREATOR(PackYoloV5Focus)

void copy_jstring(JNIEnv *env, jstring str, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!str) return;
    const char *utf = env->GetStringUTFChars(str, nullptr);
    if (!utf) return;
    size_t i = 0;
    while (i + 1 < cap && utf[i] != '\0') {
        dst[i] = utf[i];
        ++i;
    }
    dst[i] = '\0';
    env->ReleaseStringUTFChars(str, utf);
}

std::string jstring_to_std(JNIEnv *env, jstring str) {
    if (!str) return {};
    const char *utf = env->GetStringUTFChars(str, nullptr);
    if (!utf) return {};
    std::string out(utf);
    env->ReleaseStringUTFChars(str, utf);
    return out;
}

bool valid_pack_file_path(const std::string &path) {
    if (path.empty() || path.size() >= 2048 || path.front() != '/') return false;
    if (path.find("..") != std::string::npos) return false;
    return path.find("/no_backup/game-packs/") != std::string::npos;
}

std::string json_escape(const char *s) {
    if (!s) return "";
    std::string out;
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(s); *p; ++p) {
        switch (*p) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (*p >= 0x20u) out.push_back(static_cast<char>(*p));
                break;
        }
    }
    return out;
}

struct PackDetector {
    ncnn::Net net;
    sf_rect roi{};
    sf_rect dir_roi{};
    bool has_dir_roi = false;
    int input_size = 320;
    float confidence = 0.5f;
    float nms = 0.5f;
    std::vector<std::string> classes;
    std::string input_blob = "in0";
    std::string output_blob = "out0";
    mapassist::ExactRoiCache cache;
    std::string cached_json = "[]";
};

struct RawDet {
    float x0, y0, x1, y1;
    float confidence;
    int class_id;
};

float det_iou(const RawDet &a, const RawDet &b) {
    const float iw = std::max(0.0f, std::min(a.x1, b.x1) - std::max(a.x0, b.x0));
    const float ih = std::max(0.0f, std::min(a.y1, b.y1) - std::max(a.y0, b.y0));
    const float inter = iw * ih;
    const float ua = std::max(0.0f, a.x1 - a.x0) * std::max(0.0f, a.y1 - a.y0)
            + std::max(0.0f, b.x1 - b.x0) * std::max(0.0f, b.y1 - b.y0) - inter;
    return ua > 0.0f ? inter / ua : 0.0f;
}

struct PackCrnnOcr {
    ncnn::Net net;
    std::vector<std::string> dict;  // 1-indexed (index 0 is CTC blank)
    int input_height = 48;
    std::string input_blob = "in0";
    std::string output_blob = "out0";
};

}  // namespace

extern "C" {

JNIEXPORT jlong JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeLuaCreate(
        JNIEnv *env, jclass, jstring source,
        jint maxMemoryBytes, jint maxInstructions, jint maxFrameMs, jint maxFaults) {
    if (!source) return 0;
    const char *utf = env->GetStringUTFChars(source, nullptr);
    if (!utf) return 0;
    const size_t len = std::strlen(utf);

    sf_lua_limits limits{};
    sf_lua_default_limits(&limits);
    if (maxMemoryBytes > 0) limits.max_memory_bytes = static_cast<size_t>(maxMemoryBytes);
    if (maxInstructions > 0) limits.max_instructions = maxInstructions;
    if (maxFrameMs > 0) limits.max_frame_ms = maxFrameMs;
    if (maxFaults > 0) limits.max_consecutive_faults = maxFaults;

    sf_lua_sandbox *sb = nullptr;
    char err[SF_LUA_MAX_ERROR_BYTES]{};
    const int rc = sf_lua_sandbox_create(utf, len, &limits, &sb, err, sizeof(err));
    env->ReleaseStringUTFChars(source, utf);
    if (rc != SF_LUA_OK || !sb) return 0;
    return reinterpret_cast<jlong>(sb);
}

JNIEXPORT void JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeLuaReset(JNIEnv *, jclass, jlong handle) {
    sf_lua_sandbox_reset(reinterpret_cast<sf_lua_sandbox *>(handle));
}

JNIEXPORT void JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeLuaDestroy(JNIEnv *, jclass, jlong handle) {
    sf_lua_sandbox_destroy(reinterpret_cast<sf_lua_sandbox *>(handle));
}

JNIEXPORT jstring JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeLuaStepJson(
        JNIEnv *env, jclass, jlong handle,
        jlong timestampMs, jint screenW, jint screenH,
        jobjectArray detLabels, jintArray detClassIds, jfloatArray detConfs,
        jfloatArray detBoxesFlat, jintArray detSectors, jfloatArray detPans, jfloatArray detDistances,
        jobjectArray stateWatcherIds, jintArray stateIds, jintArray prevStateIds,
        jobjectArray stateLabels, jfloatArray stateConfidences,
        jbooleanArray stateChanged, jbooleanArray stateTriggered,
        jobjectArray ocrWatcherIds, jobjectArray ocrTexts,
        jfloatArray ocrConfidences, jbooleanArray ocrChanged, jbooleanArray ocrTriggered) {
    auto *sb = reinterpret_cast<sf_lua_sandbox *>(handle);
    if (!sb) return env->NewStringUTF("{\"status\":6,\"intents\":[]}");

    std::vector<sf_detection_input> dets;
    if (detLabels && detClassIds && detConfs && detBoxesFlat && detSectors && detPans && detDistances) {
        const jsize n = std::min<jsize>(env->GetArrayLength(detLabels), 64);
        if (n > 0 && env->GetArrayLength(detBoxesFlat) >= n * 4) {
            jint *cids = env->GetIntArrayElements(detClassIds, nullptr);
            jfloat *confs = env->GetFloatArrayElements(detConfs, nullptr);
            jfloat *boxes = env->GetFloatArrayElements(detBoxesFlat, nullptr);
            jint *secs = env->GetIntArrayElements(detSectors, nullptr);
            jfloat *pans = env->GetFloatArrayElements(detPans, nullptr);
            jfloat *dists = env->GetFloatArrayElements(detDistances, nullptr);
            dets.resize(static_cast<size_t>(n));
            for (jsize i = 0; i < n; ++i) {
                auto lbl = static_cast<jstring>(env->GetObjectArrayElement(detLabels, i));
                copy_jstring(env, lbl, dets[i].label, sizeof(dets[i].label));
                if (lbl) env->DeleteLocalRef(lbl);
                dets[i].class_id = cids[i];
                dets[i].confidence = confs[i];
                dets[i].bbox = {boxes[i * 4 + 0], boxes[i * 4 + 1], boxes[i * 4 + 2], boxes[i * 4 + 3]};
                dets[i].sector = secs[i];
                dets[i].pan = pans[i];
                dets[i].distance = dists[i];
            }
            env->ReleaseIntArrayElements(detClassIds, cids, JNI_ABORT);
            env->ReleaseFloatArrayElements(detConfs, confs, JNI_ABORT);
            env->ReleaseFloatArrayElements(detBoxesFlat, boxes, JNI_ABORT);
            env->ReleaseIntArrayElements(detSectors, secs, JNI_ABORT);
            env->ReleaseFloatArrayElements(detPans, pans, JNI_ABORT);
            env->ReleaseFloatArrayElements(detDistances, dists, JNI_ABORT);
        }
    }

    std::vector<sf_state_input> states;
    if (stateWatcherIds && stateIds && prevStateIds && stateLabels &&
        stateConfidences && stateChanged && stateTriggered) {
        const jsize n = std::min<jsize>(env->GetArrayLength(stateWatcherIds), 32);
        jint *sids = env->GetIntArrayElements(stateIds, nullptr);
        jint *pids = env->GetIntArrayElements(prevStateIds, nullptr);
        jfloat *confs = env->GetFloatArrayElements(stateConfidences, nullptr);
        jboolean *chgs = env->GetBooleanArrayElements(stateChanged, nullptr);
        jboolean *trgs = env->GetBooleanArrayElements(stateTriggered, nullptr);
        states.resize(static_cast<size_t>(n));
        for (jsize i = 0; i < n; ++i) {
            auto wid = static_cast<jstring>(env->GetObjectArrayElement(stateWatcherIds, i));
            auto lbl = static_cast<jstring>(env->GetObjectArrayElement(stateLabels, i));
            copy_jstring(env, wid, states[i].watcher_id, sizeof(states[i].watcher_id));
            copy_jstring(env, lbl, states[i].label, sizeof(states[i].label));
            if (wid) env->DeleteLocalRef(wid);
            if (lbl) env->DeleteLocalRef(lbl);
            states[i].state_id = sids[i];
            states[i].prev_state_id = pids[i];
            states[i].confidence = confs[i];
            states[i].changed = chgs[i] ? 1 : 0;
            states[i].triggered = trgs[i] ? 1 : 0;
        }
        env->ReleaseIntArrayElements(stateIds, sids, JNI_ABORT);
        env->ReleaseIntArrayElements(prevStateIds, pids, JNI_ABORT);
        env->ReleaseFloatArrayElements(stateConfidences, confs, JNI_ABORT);
        env->ReleaseBooleanArrayElements(stateChanged, chgs, JNI_ABORT);
        env->ReleaseBooleanArrayElements(stateTriggered, trgs, JNI_ABORT);
    }

    std::vector<sf_ocr_input> ocr_list;
    if (ocrWatcherIds && ocrTexts && ocrConfidences && ocrChanged && ocrTriggered) {
        const jsize n = std::min<jsize>(env->GetArrayLength(ocrWatcherIds), 16);
        jfloat *confs = env->GetFloatArrayElements(ocrConfidences, nullptr);
        jboolean *chgs = env->GetBooleanArrayElements(ocrChanged, nullptr);
        jboolean *trgs = env->GetBooleanArrayElements(ocrTriggered, nullptr);
        ocr_list.resize(static_cast<size_t>(n));
        for (jsize i = 0; i < n; ++i) {
            auto wid = static_cast<jstring>(env->GetObjectArrayElement(ocrWatcherIds, i));
            auto txt = static_cast<jstring>(env->GetObjectArrayElement(ocrTexts, i));
            copy_jstring(env, wid, ocr_list[i].watcher_id, sizeof(ocr_list[i].watcher_id));
            copy_jstring(env, txt, ocr_list[i].text, sizeof(ocr_list[i].text));
            if (wid) env->DeleteLocalRef(wid);
            if (txt) env->DeleteLocalRef(txt);
            ocr_list[i].confidence = confs[i];
            ocr_list[i].changed = chgs[i] ? 1 : 0;
            ocr_list[i].triggered = trgs[i] ? 1 : 0;
        }
        env->ReleaseFloatArrayElements(ocrConfidences, confs, JNI_ABORT);
        env->ReleaseBooleanArrayElements(ocrChanged, chgs, JNI_ABORT);
        env->ReleaseBooleanArrayElements(ocrTriggered, trgs, JNI_ABORT);
    }

    sf_frame_observation obs{};
    obs.timestamp_ms = timestampMs;
    obs.screen_width = screenW;
    obs.screen_height = screenH;
    obs.detections = dets.empty() ? nullptr : dets.data();
    obs.detection_count = static_cast<int>(dets.size());
    obs.states = states.empty() ? nullptr : states.data();
    obs.state_count = static_cast<int>(states.size());
    obs.ocr = ocr_list.empty() ? nullptr : ocr_list.data();
    obs.ocr_count = static_cast<int>(ocr_list.size());

    sf_cue_intent intents[SF_LUA_MAX_INTENTS]{};
    int count = 0;
    const int status = sf_lua_sandbox_step(sb, &obs, intents, SF_LUA_MAX_INTENTS, &count);
    sf_lua_stats stats{};
    sf_lua_sandbox_read_stats(sb, &stats);

    std::string json = "{\"status\":" + std::to_string(status)
            + ",\"tripped\":" + std::string(stats.tripped ? "true" : "false")
            + ",\"elapsed_us\":" + std::to_string(stats.last_elapsed_us)
            + ",\"memory_bytes\":" + std::to_string(stats.memory_bytes)
            + ",\"error\":\"" + json_escape(stats.last_error) + "\",\"intents\":[";
    for (int i = 0; i < count; ++i) {
        if (i > 0) json += ",";
        const auto &it = intents[i];
        json += "{\"kind\":\"" + json_escape(it.kind)
                + "\",\"text\":\"" + json_escape(it.text)
                + "\",\"direction\":" + std::to_string(it.direction)
                + ",\"pan\":" + (std::isfinite(it.pan) ? std::to_string(it.pan) : "null")
                + ",\"haptic\":" + std::to_string(it.haptic)
                + ",\"tone\":" + std::to_string(it.tone)
                + ",\"priority\":" + std::to_string(it.priority)
                + ",\"cooldown_ms\":" + std::to_string(it.cooldown_ms)
                + ",\"ttl_ms\":" + std::to_string(it.ttl_ms);
        if (it.has_highlight) {
            json += ",\"highlight\":{\"x\":" + std::to_string(it.highlight_rect.x)
                    + ",\"y\":" + std::to_string(it.highlight_rect.y)
                    + ",\"w\":" + std::to_string(it.highlight_rect.w)
                    + ",\"h\":" + std::to_string(it.highlight_rect.h)
                    + ",\"label\":\"" + json_escape(it.highlight_label) + "\"}";
        }
        json += "}";
    }
    json += "]}";
    return env->NewStringUTF(json.c_str());
}

JNIEXPORT jlong JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeStateWatcherCreate(
        JNIEnv *env, jclass,
        jfloat rx, jfloat ry, jfloat rw, jfloat rh,
        jint maxDhash, jfloat maxLumaMae, jfloat maxChromaMae, jfloat minMargin,
        jint confirmFrames, jlong cooldownMs, jint triggerMode,
        jintArray stateIds, jobjectArray labels,
        jlongArray dhashes, jlongArray activeMasks,
        jbyteArray lumaPacked, jbyteArray chromaPacked) {
    if (!stateIds || !labels || !dhashes || !activeMasks || !lumaPacked || !chromaPacked) return 0;
    const jsize count = env->GetArrayLength(stateIds);
    if (count < 1 || count > 64) return 0;
    if (env->GetArrayLength(lumaPacked) != count * 64 ||
        env->GetArrayLength(chromaPacked) != count * 32) return 0;

    sf_state_watcher_config cfg{};
    cfg.roi = {rx, ry, rw, rh};
    cfg.max_dhash_distance = maxDhash;
    cfg.max_luma_mae = maxLumaMae;
    cfg.max_chroma_mae = maxChromaMae;
    cfg.min_margin = minMargin;
    cfg.confirm_frames = confirmFrames;
    cfg.cooldown_ms = cooldownMs;
    cfg.trigger_mode = triggerMode;

    jint *ids = env->GetIntArrayElements(stateIds, nullptr);
    jlong *dh = env->GetLongArrayElements(dhashes, nullptr);
    jlong *masks = env->GetLongArrayElements(activeMasks, nullptr);
    jbyte *luma = env->GetByteArrayElements(lumaPacked, nullptr);
    jbyte *chroma = env->GetByteArrayElements(chromaPacked, nullptr);

    std::vector<sf_state_template> templates(static_cast<size_t>(count));
    for (jsize i = 0; i < count; ++i) {
        templates[i].state_id = ids[i];
        auto lbl = static_cast<jstring>(env->GetObjectArrayElement(labels, i));
        copy_jstring(env, lbl, templates[i].label, sizeof(templates[i].label));
        if (lbl) env->DeleteLocalRef(lbl);
        templates[i].descriptor.dhash = static_cast<uint64_t>(dh[i]);
        templates[i].descriptor.active_mask = static_cast<uint64_t>(masks[i]);
        std::memcpy(templates[i].descriptor.luma, luma + i * 64, 64);
        std::memcpy(templates[i].descriptor.chroma, chroma + i * 32, 32);
    }

    env->ReleaseIntArrayElements(stateIds, ids, JNI_ABORT);
    env->ReleaseLongArrayElements(dhashes, dh, JNI_ABORT);
    env->ReleaseLongArrayElements(activeMasks, masks, JNI_ABORT);
    env->ReleaseByteArrayElements(lumaPacked, luma, JNI_ABORT);
    env->ReleaseByteArrayElements(chromaPacked, chroma, JNI_ABORT);

    sf_state_watcher *watcher = sf_state_watcher_create(&cfg, templates.data(), static_cast<int>(count));
    return reinterpret_cast<jlong>(watcher);
}

JNIEXPORT void JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeStateWatcherDestroy(JNIEnv *, jclass, jlong handle) {
    sf_state_watcher_destroy(reinterpret_cast<sf_state_watcher *>(handle));
}

JNIEXPORT jintArray JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeStateWatcherStep(
        JNIEnv *env, jclass, jlong handle,
        jobject rgbaBuffer, jint width, jint height, jint rowStride, jlong nowMs) {
    auto *watcher = reinterpret_cast<sf_state_watcher *>(handle);
    if (!watcher || !rgbaBuffer) return nullptr;
    auto *rgba = static_cast<const uint8_t *>(env->GetDirectBufferAddress(rgbaBuffer));
    const jlong cap = env->GetDirectBufferCapacity(rgbaBuffer);
    if (!rgba || height <= 0 || rowStride < width * 4 || cap < static_cast<jlong>(rowStride) * height) {
        return nullptr;
    }
    sf_state_observation obs{};
    if (!sf_state_watcher_step(watcher, rgba, width, height, rowStride, nowMs, &obs)) {
        return nullptr;
    }
    jint packed[5] = {
        obs.state_id,
        obs.prev_state_id,
        static_cast<jint>(std::lround(obs.confidence * 1000.0f)),
        obs.changed,
        obs.triggered
    };
    jintArray out = env->NewIntArray(5);
    if (out) env->SetIntArrayRegion(out, 0, 5, packed);
    return out;
}

/* ==================== OCR Gate + Built-in HUD OCR ==================== */

JNIEXPORT jlong JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeOcrGateCreate(
        JNIEnv *, jclass,
        jfloat rx, jfloat ry, jfloat rw, jfloat rh,
        jlong minIntervalMs, jint minDhashDiff, jfloat minLumaDelta,
        jint confirmFrames, jlong cooldownMs) {
    sf_ocr_gate_config cfg{};
    cfg.roi = {rx, ry, rw, rh};
    cfg.min_interval_ms = minIntervalMs;
    cfg.min_dhash_diff = minDhashDiff;
    cfg.min_luma_delta = minLumaDelta;
    cfg.confirm_frames = confirmFrames;
    cfg.cooldown_ms = cooldownMs;
    return reinterpret_cast<jlong>(sf_ocr_gate_create(&cfg));
}

JNIEXPORT void JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeOcrGateDestroy(JNIEnv *, jclass, jlong handle) {
    sf_ocr_gate_destroy(reinterpret_cast<sf_ocr_gate *>(handle));
}

JNIEXPORT jboolean JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeOcrGateShouldRun(
        JNIEnv *env, jclass, jlong handle,
        jobject rgbaBuffer, jint width, jint height, jint rowStride, jlong nowMs) {
    auto *gate = reinterpret_cast<sf_ocr_gate *>(handle);
    if (!gate || !rgbaBuffer) return JNI_FALSE;
    auto *rgba = static_cast<const uint8_t *>(env->GetDirectBufferAddress(rgbaBuffer));
    const jlong cap = env->GetDirectBufferCapacity(rgbaBuffer);
    if (!rgba || height <= 0 || rowStride < width * 4 || cap < static_cast<jlong>(rowStride) * height) {
        return JNI_FALSE;
    }
    return sf_ocr_gate_should_run(gate, rgba, width, height, rowStride, nowMs) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeOcrReadHud(
        JNIEnv *env, jclass,
        jobject rgbaBuffer, jint width, jint height, jint rowStride,
        jfloat rx, jfloat ry, jfloat rw, jfloat rh,
        jint mode, jboolean allowDash, jboolean allowSymbols, jint maxChroma, jint minLuma,
        jbyteArray customChars, jbyteArray customPatchesPacked) {
    if (!rgbaBuffer) return env->NewStringUTF("0|");
    auto *rgba = static_cast<const uint8_t *>(env->GetDirectBufferAddress(rgbaBuffer));
    const jlong cap = env->GetDirectBufferCapacity(rgbaBuffer);
    if (!rgba || height <= 0 || rowStride < width * 4 || cap < static_cast<jlong>(rowStride) * height) {
        return env->NewStringUTF("0|");
    }

    sf_ocr_read_config cfg{};
    sf_ocr_default_read_config(&cfg);
    cfg.roi = {rx, ry, rw, rh};
    cfg.mode = mode;
    cfg.allow_dash = allowDash ? 1 : 0;
    cfg.allow_symbols = allowSymbols ? 1 : 0;
    if (maxChroma > 0) cfg.max_chroma = maxChroma;
    if (minLuma > 0) cfg.min_luma = minLuma;

    std::vector<sf_ocr_glyph_template> customs;
    if (customChars && customPatchesPacked) {
        const jsize count = std::min<jsize>(env->GetArrayLength(customChars), SF_OCR_MAX_CUSTOM_TEMPLATES);
        if (count > 0 && env->GetArrayLength(customPatchesPacked) >= count * SF_OCR_GLYPH_PIXELS) {
            jbyte *ch = env->GetByteArrayElements(customChars, nullptr);
            jbyte *px = env->GetByteArrayElements(customPatchesPacked, nullptr);
            customs.resize(static_cast<size_t>(count));
            for (jsize i = 0; i < count; ++i) {
                customs[i].ch = static_cast<char>(ch[i]);
                std::memcpy(customs[i].pixels, px + i * SF_OCR_GLYPH_PIXELS, SF_OCR_GLYPH_PIXELS);
            }
            env->ReleaseByteArrayElements(customChars, ch, JNI_ABORT);
            env->ReleaseByteArrayElements(customPatchesPacked, px, JNI_ABORT);
        }
    }

    sf_ocr_read_result res{};
    if (!sf_ocr_read_hud(rgba, width, height, rowStride, &cfg,
                         customs.empty() ? nullptr : customs.data(),
                         static_cast<int>(customs.size()), &res)) {
        return env->NewStringUTF("0|");
    }
    const int conf_milli = static_cast<int>(std::lround(res.confidence * 1000.0f));
    const std::string out = std::to_string(conf_milli) + "|" + std::string(res.text);
    return env->NewStringUTF(out.c_str());
}

JNIEXPORT jstring JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeOcrGateSubmitText(
        JNIEnv *env, jclass, jlong handle, jstring text, jfloat confidence, jlong nowMs) {
    auto *gate = reinterpret_cast<sf_ocr_gate *>(handle);
    if (!gate) return env->NewStringUTF("0|0|0|");
    const std::string utf = jstring_to_std(env, text);
    sf_ocr_observation obs{};
    if (!sf_ocr_gate_submit_text(gate, utf.c_str(), confidence, nowMs, &obs)) {
        return env->NewStringUTF("0|0|0|");
    }
    const int conf_milli = static_cast<int>(std::lround(obs.confidence * 1000.0f));
    const std::string out = std::to_string(obs.changed) + "|" + std::to_string(obs.triggered)
            + "|" + std::to_string(conf_milli) + "|" + std::string(obs.text);
    return env->NewStringUTF(out.c_str());
}

/* ==================== Optional ncnn CRNN Chinese OCR ==================== */

JNIEXPORT jlong JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeOcrCrnnCreate(
        JNIEnv *env, jclass,
        jstring paramPath, jstring binPath, jstring dictPath,
        jint inputHeight, jstring inputBlob, jstring outputBlob) {
    const std::string param = jstring_to_std(env, paramPath);
    const std::string bin = jstring_to_std(env, binPath);
    const std::string dict = jstring_to_std(env, dictPath);
    if (!valid_pack_file_path(param) || !valid_pack_file_path(bin) || !valid_pack_file_path(dict)) {
        return 0;
    }
    auto ocr = std::make_unique<PackCrnnOcr>();
    ocr->input_height = std::clamp(static_cast<int>(inputHeight), 24, 96);
    const std::string ib = jstring_to_std(env, inputBlob);
    const std::string ob = jstring_to_std(env, outputBlob);
    if (!ib.empty()) ocr->input_blob = ib;
    if (!ob.empty()) ocr->output_blob = ob;

    std::ifstream in(dict);
    if (!in.is_open()) return 0;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        ocr->dict.push_back(line);
        if (ocr->dict.size() >= 16384) break;
    }
    if (ocr->dict.empty()) return 0;

    ocr->net.opt.lightmode = true;
    ocr->net.opt.num_threads = 2;
    ocr->net.opt.openmp_blocktime = 0;
    ocr->net.opt.use_vulkan_compute = false;
    if (ocr->net.load_param(param.c_str()) != 0 || ocr->net.load_model(bin.c_str()) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "Failed to load pack CRNN OCR model");
        return 0;
    }
    return reinterpret_cast<jlong>(ocr.release());
}

JNIEXPORT void JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeOcrCrnnDestroy(JNIEnv *, jclass, jlong handle) {
    delete reinterpret_cast<PackCrnnOcr *>(handle);
}

JNIEXPORT jstring JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeOcrCrnnRun(
        JNIEnv *env, jclass, jlong handle,
        jobject rgbaBuffer, jint width, jint height, jint rowStride,
        jfloat rx, jfloat ry, jfloat rw, jfloat rh) {
    auto *ocr = reinterpret_cast<PackCrnnOcr *>(handle);
    if (!ocr || !rgbaBuffer) return env->NewStringUTF("0|");
    auto *rgba = static_cast<const uint8_t *>(env->GetDirectBufferAddress(rgbaBuffer));
    const jlong cap = env->GetDirectBufferCapacity(rgbaBuffer);
    if (!rgba || height <= 0 || rowStride < width * 4 || cap < static_cast<jlong>(rowStride) * height) {
        return env->NewStringUTF("0|");
    }
    const int x0 = std::clamp(static_cast<int>(std::floor(rx * width)), 0, width);
    const int y0 = std::clamp(static_cast<int>(std::floor(ry * height)), 0, height);
    const int x1 = std::clamp(static_cast<int>(std::ceil((rx + rw) * width)), x0, width);
    const int y1 = std::clamp(static_cast<int>(std::ceil((ry + rh) * height)), y0, height);
    const int cw = x1 - x0;
    const int ch = y1 - y0;
    if (cw < 4 || ch < 4) return env->NewStringUTF("0|");

    const int dst_h = ocr->input_height;
    const int dst_w = std::clamp(static_cast<int>(std::lround(static_cast<float>(cw) * dst_h / ch)), 16, 640);
    ncnn::Mat in = ncnn::Mat::from_pixels_roi_resize(
            rgba, ncnn::Mat::PIXEL_RGBA2BGR, width, height, rowStride, x0, y0, cw, ch, dst_w, dst_h);
    if (in.empty()) return env->NewStringUTF("0|");
    const float mean[3] = {127.5f, 127.5f, 127.5f};
    const float norm[3] = {1.0f / 127.5f, 1.0f / 127.5f, 1.0f / 127.5f};
    in.substract_mean_normalize(mean, norm);

    ncnn::Extractor ex = ocr->net.create_extractor();
    ex.set_light_mode(true);
    ncnn::Mat out;
    if (ex.input(ocr->input_blob.c_str(), in) != 0 || ex.extract(ocr->output_blob.c_str(), out) != 0 ||
        out.empty() || out.dims < 2) {
        return env->NewStringUTF("0|");
    }

    // CTC greedy decode: rows = timesteps, cols = classes (0 = blank, 1..dict.size() = chars)
    const int steps = out.h;
    const int vocab = out.w;
    int prev = 0;
    std::string text;
    float score_sum = 0.0f;
    int token_count = 0;
    for (int t = 0; t < steps; ++t) {
        const float *row = out.row(t);
        int best_idx = 0;
        float best_val = row[0];
        for (int c = 1; c < vocab; ++c) {
            if (row[c] > best_val) {
                best_val = row[c];
                best_idx = c;
            }
        }
        if (best_idx > 0 && best_idx != prev) {
            const size_t di = static_cast<size_t>(best_idx - 1);
            if (di < ocr->dict.size()) {
                if (text.size() + ocr->dict[di].size() < SF_MAX_OCR_TEXT_BYTES - 1) {
                    text += ocr->dict[di];
                    score_sum += std::clamp(best_val, 0.0f, 1.0f);
                    token_count++;
                }
            }
        }
        prev = best_idx;
    }
    const int conf_milli = token_count > 0
            ? static_cast<int>(std::lround((score_sum / static_cast<float>(token_count)) * 1000.0f)) : 0;
    const std::string packed = std::to_string(conf_milli) + "|" + text;
    return env->NewStringUTF(packed.c_str());
}

/* ==================== Generic .sfpack YOLOX-ncnn Detector ==================== */

JNIEXPORT jlong JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeDetectorCreate(
        JNIEnv *env, jclass,
        jstring paramPath, jstring binPath,
        jfloat rx, jfloat ry, jfloat rw, jfloat rh,
        jboolean hasDirRoi, jfloat drx, jfloat dry, jfloat drw, jfloat drh,
        jint inputSize, jfloat confidence, jfloat nms,
        jobjectArray classNames) {
    const std::string param = jstring_to_std(env, paramPath);
    const std::string bin = jstring_to_std(env, binPath);
    if (!valid_pack_file_path(param) || !valid_pack_file_path(bin) ||
        !mapassist_yolox::valid_input_size(inputSize) || !classNames) {
        return 0;
    }
    const jsize n_cls = env->GetArrayLength(classNames);
    if (n_cls < 1 || n_cls > mapassist_yolox::kClassCountLimit) return 0;

    auto det = std::make_unique<PackDetector>();
    det->roi = {rx, ry, rw, rh};
    det->has_dir_roi = hasDirRoi == JNI_TRUE;
    det->dir_roi = {drx, dry, drw, drh};
    det->input_size = inputSize;
    det->confidence = std::clamp(static_cast<float>(confidence), 0.05f, 0.99f);
    det->nms = std::clamp(static_cast<float>(nms), 0.1f, 0.95f);
    det->classes.reserve(static_cast<size_t>(n_cls));
    for (jsize i = 0; i < n_cls; ++i) {
        auto s = static_cast<jstring>(env->GetObjectArrayElement(classNames, i));
        det->classes.push_back(jstring_to_std(env, s));
        if (s) env->DeleteLocalRef(s);
    }

    det->net.opt.lightmode = true;
    det->net.opt.num_threads = 2;
    det->net.opt.openmp_blocktime = 0;
    det->net.opt.use_packing_layout = true;
    det->net.opt.use_vulkan_compute = false;
    det->net.register_custom_layer("YoloV5Focus", PackYoloV5Focus_layer_creator);
    if (det->net.load_param(param.c_str()) != 0 || det->net.load_model(bin.c_str()) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, kLogTag, "Failed to load pack YOLOX model");
        return 0;
    }
    return reinterpret_cast<jlong>(det.release());
}

JNIEXPORT void JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeDetectorDestroy(JNIEnv *, jclass, jlong handle) {
    delete reinterpret_cast<PackDetector *>(handle);
}

JNIEXPORT jstring JNICALL
Java_com_openkhub_sensefield_PackRuntimeBridge_nativeDetectorStepJson(
        JNIEnv *env, jclass, jlong handle,
        jobject rgbaBuffer, jint width, jint height, jint rowStride) {
    auto *det = reinterpret_cast<PackDetector *>(handle);
    if (!det || !rgbaBuffer) return env->NewStringUTF("[]");
    auto *rgba = static_cast<const uint8_t *>(env->GetDirectBufferAddress(rgbaBuffer));
    const jlong cap = env->GetDirectBufferCapacity(rgbaBuffer);
    if (!rgba || height <= 0 || rowStride < width * 4 || cap < static_cast<jlong>(rowStride) * height) {
        return env->NewStringUTF("[]");
    }

    const int x0 = std::clamp(static_cast<int>(std::floor(det->roi.x * width)), 0, width);
    const int y0 = std::clamp(static_cast<int>(std::floor(det->roi.y * height)), 0, height);
    const int x1 = std::clamp(static_cast<int>(std::ceil((det->roi.x + det->roi.w) * width)), x0, width);
    const int y1 = std::clamp(static_cast<int>(std::ceil((det->roi.y + det->roi.h) * height)), y0, height);
    const int cw = x1 - x0;
    const int ch = y1 - y0;
    if (cw < 4 || ch < 4) return env->NewStringUTF("[]");

    const mapassist::ExactRoiCache::Rect cache_roi{x0, y0, cw, ch};
    if (det->cache.matches(rgba, width, height, rowStride, cache_roi)) {
        return env->NewStringUTF(det->cached_json.c_str());
    }

    const int target = det->input_size;
    const float scale = std::min(static_cast<float>(target) / cw, static_cast<float>(target) / ch);
    const int rw = std::max(1, static_cast<int>(cw * scale));
    const int rh = std::max(1, static_cast<int>(ch * scale));
    ncnn::Mat resized = mapassist_yolox::resize_roi_rgba_to_bgr(rgba, width, height, rowStride, x0, y0, cw, ch, rw, rh);
    if (resized.empty()) return env->NewStringUTF("[]");
    ncnn::Mat input = mapassist_yolox::pad_resized_to_square(resized, target, det->net.opt);
    if (input.empty()) return env->NewStringUTF("[]");

    ncnn::Extractor ex = det->net.create_extractor();
    ex.set_light_mode(true);
    ncnn::Mat output;
    if (ex.input(det->input_blob.c_str(), input) != 0 || ex.extract(det->output_blob.c_str(), output) != 0 ||
        output.empty() || output.dims != 2 || output.elempack != 1 ||
        !mapassist_yolox::valid_output_shape(target, static_cast<int>(det->classes.size()), output.h, output.w)) {
        return env->NewStringUTF("[]");
    }

    std::vector<RawDet> props;
    int anchor = 0;
    for (const int stride : mapassist_yolox::kStrides) {
        const int grid = target / stride;
        for (int gy = 0; gy < grid; ++gy) {
            for (int gx = 0; gx < grid; ++gx, ++anchor) {
                if (anchor >= output.h) break;
                const float *row = output.row(anchor);
                if (!std::isfinite(row[4])) continue;
                int best_c = -1;
                float best_conf = -1.0f;
                for (size_t c = 0; c < det->classes.size(); ++c) {
                    const float score = row[4] * row[5 + c];
                    if (std::isfinite(score) && score >= det->confidence && score > best_conf) {
                        best_conf = score;
                        best_c = static_cast<int>(c);
                    }
                }
                if (best_c < 0) continue;
                const float cx = (row[0] + gx) * stride;
                const float cy = (row[1] + gy) * stride;
                const float bw = std::exp(std::clamp(row[2], -10.0f, 10.0f)) * stride;
                const float bh = std::exp(std::clamp(row[3], -10.0f, 10.0f)) * stride;
                RawDet d{
                    std::clamp((cx - bw * 0.5f) / scale, 0.0f, static_cast<float>(cw)),
                    std::clamp((cy - bh * 0.5f) / scale, 0.0f, static_cast<float>(ch)),
                    std::clamp((cx + bw * 0.5f) / scale, 0.0f, static_cast<float>(cw)),
                    std::clamp((cy + bh * 0.5f) / scale, 0.0f, static_cast<float>(ch)),
                    best_conf,
                    best_c
                };
                if (d.x1 - d.x0 >= 1.0f && d.y1 - d.y0 >= 1.0f) props.push_back(d);
            }
        }
    }

    std::sort(props.begin(), props.end(), [](const RawDet &a, const RawDet &b) {
        return a.confidence > b.confidence;
    });
    std::vector<RawDet> kept;
    for (const RawDet &cand : props) {
        bool overlap = false;
        for (const RawDet &ex_det : kept) {
            if (cand.class_id == ex_det.class_id && det_iou(cand, ex_det) > det->nms) {
                overlap = true;
                break;
            }
        }
        if (!overlap) kept.push_back(cand);
        if (kept.size() >= 32) break;
    }

    // Reference origin for sector/distance: highest-confidence "player" detection, else direction ROI center.
    const sf_rect ref_roi = det->has_dir_roi ? det->dir_roi : det->roi;
    float origin_x = ref_roi.x + ref_roi.w * 0.5f;
    float origin_y = ref_roi.y + ref_roi.h * 0.5f;
    const float ref_span = std::max(0.01f, std::min(ref_roi.w, ref_roi.h));
    for (const RawDet &d : kept) {
        if (det->classes[static_cast<size_t>(d.class_id)] == "player") {
            origin_x = (x0 + 0.5f * (d.x0 + d.x1)) / static_cast<float>(width);
            origin_y = (y0 + 0.5f * (d.y0 + d.y1)) / static_cast<float>(height);
            break;
        }
    }

    std::string json = "[";
    for (size_t i = 0; i < kept.size(); ++i) {
        if (i > 0) json += ",";
        const RawDet &d = kept[i];
        const float nx = (x0 + d.x0) / static_cast<float>(width);
        const float ny = (y0 + d.y0) / static_cast<float>(height);
        const float nw = (d.x1 - d.x0) / static_cast<float>(width);
        const float nh = (d.y1 - d.y0) / static_cast<float>(height);
        const float cx = nx + nw * 0.5f;
        const float cy = ny + nh * 0.5f;
        int sector = 0;
        float pan = 0.0f;
        sf_sector_from_points(origin_x, origin_y, cx, cy, ref_span * 0.08f, &sector, &pan);
        const float dist = std::hypot((cx - origin_x) / ref_span, (cy - origin_y) / ref_span);
        json += "{\"label\":\"" + json_escape(det->classes[static_cast<size_t>(d.class_id)].c_str())
                + "\",\"class_id\":" + std::to_string(d.class_id)
                + ",\"confidence\":" + std::to_string(d.confidence)
                + ",\"x\":" + std::to_string(nx) + ",\"y\":" + std::to_string(ny)
                + ",\"w\":" + std::to_string(nw) + ",\"h\":" + std::to_string(nh)
                + ",\"sector\":" + std::to_string(sector)
                + ",\"pan\":" + std::to_string(pan)
                + ",\"distance\":" + std::to_string(dist) + "}";
    }
    json += "]";

    det->cache.store(rgba, width, height, rowStride, cache_roi);
    det->cached_json = json;
    return env->NewStringUTF(json.c_str());
}

}  // extern "C"
