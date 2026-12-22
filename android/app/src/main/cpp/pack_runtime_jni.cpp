#include <jni.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "pack_lua_sandbox.h"
#include "pack_primitives.h"

namespace {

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
        jobjectArray stateWatcherIds, jintArray stateIds, jintArray prevStateIds,
        jobjectArray stateLabels, jfloatArray stateConfidences,
        jbooleanArray stateChanged, jbooleanArray stateTriggered,
        jobjectArray ocrWatcherIds, jobjectArray ocrTexts,
        jfloatArray ocrConfidences, jbooleanArray ocrChanged, jbooleanArray ocrTriggered) {
    auto *sb = reinterpret_cast<sf_lua_sandbox *>(handle);
    if (!sb) return env->NewStringUTF("{\"status\":6,\"intents\":[]}");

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

}  // extern "C"
