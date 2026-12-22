package com.openkhub.sensefield;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/**
 * JNI bridge to the unified native pack runtime (Lua 5.4.7 pure sandbox,
 * native ROI state watcher, native HUD/CRNN OCR + pixel-change gate, and
 * generic YOLOX-ncnn detector) plus pure-JVM CueIntent -> CueRequest translation.
 */
final class PackRuntimeBridge {
    private static volatile boolean nativeLoaded;

    private PackRuntimeBridge() {}

    static synchronized void ensureNativeLoaded() {
        if (!nativeLoaded) {
            System.loadLibrary("pack_runtime_jni");
            nativeLoaded = true;
        }
    }

    static native long nativeLuaCreate(
            String source, int maxMemoryBytes, int maxInstructions, int maxFrameMs, int maxFaults);

    static native void nativeLuaReset(long handle);

    static native void nativeLuaDestroy(long handle);

    static native String nativeLuaStepJson(
            long handle, long timestampMs, int screenW, int screenH,
            String[] detLabels, int[] detClassIds, float[] detConfs,
            float[] detBoxesFlat, int[] detSectors, float[] detPans, float[] detDistances,
            String[] stateWatcherIds, int[] stateIds, int[] prevStateIds,
            String[] stateLabels, float[] stateConfidences,
            boolean[] stateChanged, boolean[] stateTriggered,
            String[] ocrWatcherIds, String[] ocrTexts,
            float[] ocrConfidences, boolean[] ocrChanged, boolean[] ocrTriggered);

    static native long nativeStateWatcherCreate(
            float rx, float ry, float rw, float rh,
            int maxDhash, float maxLumaMae, float maxChromaMae, float minMargin,
            int confirmFrames, long cooldownMs, int triggerMode,
            int[] stateIds, String[] labels,
            long[] dhashes, long[] activeMasks,
            byte[] lumaPacked, byte[] chromaPacked);

    static native void nativeStateWatcherDestroy(long handle);

    static native int[] nativeStateWatcherStep(
            long handle, ByteBuffer rgbaBuffer, int width, int height, int rowStride, long nowMs);

    static native long nativeOcrGateCreate(
            float rx, float ry, float rw, float rh,
            long minIntervalMs, int minDhashDiff, float minLumaDelta,
            int confirmFrames, long cooldownMs);

    static native void nativeOcrGateDestroy(long handle);

    static native boolean nativeOcrGateShouldRun(
            long handle, ByteBuffer rgbaBuffer, int width, int height, int rowStride, long nowMs);

    static native String nativeOcrReadHud(
            ByteBuffer rgbaBuffer, int width, int height, int rowStride,
            float rx, float ry, float rw, float rh,
            int mode, boolean allowDash, boolean allowSymbols, int maxChroma, int minLuma,
            byte[] customChars, byte[] customPatchesPacked);

    static native String nativeOcrGateSubmitText(
            long handle, String text, float confidence, long nowMs);

    static native long nativeOcrCrnnCreate(
            String paramPath, String binPath, String dictPath,
            int inputHeight, String inputBlob, String outputBlob);

    static native void nativeOcrCrnnDestroy(long handle);

    static native String nativeOcrCrnnRun(
            long handle, ByteBuffer rgbaBuffer, int width, int height, int rowStride,
            float rx, float ry, float rw, float rh);

    static native long nativeDetectorCreate(
            String paramPath, String binPath,
            float rx, float ry, float rw, float rh,
            boolean hasDirRoi, float drx, float dry, float drw, float drh,
            int inputSize, float confidence, float nms,
            String[] classNames);

    static native void nativeDetectorDestroy(long handle);

    static native String nativeDetectorStepJson(
            long handle, ByteBuffer rgbaBuffer, int width, int height, int rowStride);

    static final class OcrRead {
        final float confidence;
        final String text;

        OcrRead(float confidence, String text) {
            this.confidence = confidence;
            this.text = text == null ? "" : text;
        }
    }

    static final class OcrGateResult {
        final boolean changed;
        final boolean triggered;
        final float confidence;
        final String text;

        OcrGateResult(boolean changed, boolean triggered, float confidence, String text) {
            this.changed = changed;
            this.triggered = triggered;
            this.confidence = confidence;
            this.text = text == null ? "" : text;
        }
    }

    static final class DetectionResult {
        final String label;
        final int classId;
        final float confidence;
        final float x, y, w, h;
        final int sector;
        final float pan;
        final float distance;

        DetectionResult(String label, int classId, float confidence,
                        float x, float y, float w, float h,
                        int sector, float pan, float distance) {
            this.label = label == null ? "" : label;
            this.classId = classId;
            this.confidence = confidence;
            this.x = x;
            this.y = y;
            this.w = w;
            this.h = h;
            this.sector = sector;
            this.pan = pan;
            this.distance = distance;
        }
    }

    static OcrRead parseOcrRead(String raw) {
        if (raw == null || raw.isEmpty()) return new OcrRead(0f, "");
        int sep = raw.indexOf('|');
        if (sep < 0) return new OcrRead(0f, "");
        try {
            int milli = Integer.parseInt(raw.substring(0, sep));
            return new OcrRead(Math.max(0f, Math.min(1f, milli / 1000f)), raw.substring(sep + 1));
        } catch (NumberFormatException ignored) {
            return new OcrRead(0f, "");
        }
    }

    static OcrGateResult parseOcrGateSubmit(String raw) {
        if (raw == null || raw.isEmpty()) return new OcrGateResult(false, false, 0f, "");
        String[] parts = raw.split("\\|", 4);
        if (parts.length < 4) return new OcrGateResult(false, false, 0f, "");
        try {
            boolean changed = !"0".equals(parts[0]);
            boolean triggered = !"0".equals(parts[1]);
            float conf = Math.max(0f, Math.min(1f, Integer.parseInt(parts[2]) / 1000f));
            return new OcrGateResult(changed, triggered, conf, parts[3]);
        } catch (NumberFormatException ignored) {
            return new OcrGateResult(false, false, 0f, "");
        }
    }

    static List<DetectionResult> parseDetectionsJson(String rawJson) {
        if (rawJson == null || rawJson.isEmpty()) return Collections.emptyList();
        try {
            JSONArray arr = new JSONArray(rawJson);
            List<DetectionResult> out = new ArrayList<>(Math.min(arr.length(), 32));
            for (int i = 0; i < arr.length() && out.size() < 32; i++) {
                JSONObject o = arr.getJSONObject(i);
                out.add(new DetectionResult(
                        o.optString("label", ""),
                        o.optInt("class_id", 0),
                        (float) o.optDouble("confidence", 0.0),
                        (float) o.optDouble("x", 0.0),
                        (float) o.optDouble("y", 0.0),
                        (float) o.optDouble("w", 0.0),
                        (float) o.optDouble("h", 0.0),
                        o.optInt("sector", 0),
                        (float) o.optDouble("pan", 0.0),
                        (float) o.optDouble("distance", 0.0)));
            }
            return out;
        } catch (JSONException ignored) {
            return Collections.emptyList();
        }
    }

    static final class HighlightBox {
        final float x, y, w, h;
        final String label;

        HighlightBox(float x, float y, float w, float h, String label) {
            this.x = x;
            this.y = y;
            this.w = w;
            this.h = h;
            this.label = label == null ? "" : label;
        }
    }

    static final class CueIntent {
        final String kind;
        final String text;
        final int direction;
        final float pan;
        final int haptic;
        final int tone;
        final int priority;
        final int cooldownMs;
        final int ttlMs;
        final HighlightBox highlight;

        CueIntent(String kind, String text, int direction, float pan, int haptic, int tone,
                  int priority, int cooldownMs, int ttlMs, HighlightBox highlight) {
            this.kind = kind;
            this.text = text;
            this.direction = direction;
            this.pan = pan;
            this.haptic = haptic;
            this.tone = tone;
            this.priority = priority;
            this.cooldownMs = cooldownMs;
            this.ttlMs = ttlMs;
            this.highlight = highlight;
        }
    }

    static final class StepResult {
        final int status;
        final boolean tripped;
        final long elapsedUs;
        final long memoryBytes;
        final String error;
        final List<CueIntent> intents;

        StepResult(int status, boolean tripped, long elapsedUs, long memoryBytes,
                   String error, List<CueIntent> intents) {
            this.status = status;
            this.tripped = tripped;
            this.elapsedUs = elapsedUs;
            this.memoryBytes = memoryBytes;
            this.error = error == null ? "" : error;
            this.intents = Collections.unmodifiableList(intents);
        }
    }

    static StepResult parseStepJson(String rawJson) throws JSONException {
        JSONObject obj = new JSONObject(rawJson);
        int status = obj.optInt("status", 6);
        boolean tripped = obj.optBoolean("tripped", false);
        long elapsedUs = obj.optLong("elapsed_us", 0L);
        long memoryBytes = obj.optLong("memory_bytes", 0L);
        String error = obj.optString("error", "");
        JSONArray arr = obj.optJSONArray("intents");
        List<CueIntent> intents = new ArrayList<>();
        if (arr != null) {
            for (int i = 0; i < arr.length(); i++) {
                JSONObject it = arr.getJSONObject(i);
                String text = it.optString("text", "").trim();
                // Defense-in-depth wording filter on every runtime cue text.
                if (!text.isEmpty()) {
                    String escaped = text.replace("\\", "\\\\").replace("\"", "\\\"");
                    if (!WordingGuard.checkText("pack_intent", "return \"" + escaped + "\";").isEmpty()) {
                        continue;
                    }
                }
                float pan = it.isNull("pan") ? Float.NaN : (float) it.optDouble("pan", Double.NaN);
                HighlightBox box = null;
                JSONObject hl = it.optJSONObject("highlight");
                if (hl != null) {
                    float hx = (float) hl.optDouble("x", -1);
                    float hy = (float) hl.optDouble("y", -1);
                    float hw = (float) hl.optDouble("w", -1);
                    float hh = (float) hl.optDouble("h", -1);
                    if (hx >= 0f && hy >= 0f && hw > 0f && hh > 0f && hx + hw <= 1.001f && hy + hh <= 1.001f) {
                        box = new HighlightBox(hx, hy, hw, hh, hl.optString("label", ""));
                    }
                }
                intents.add(new CueIntent(
                        it.optString("kind", "custom"),
                        text,
                        Math.max(0, Math.min(8, it.optInt("direction", 0))),
                        pan,
                        Math.max(0, Math.min(3, it.optInt("haptic", 0))),
                        Math.max(0, Math.min(3, it.optInt("tone", 0))),
                        Math.max(0, Math.min(100, it.optInt("priority", 50))),
                        Math.max(250, Math.min(60000, it.optInt("cooldown_ms", 2000))),
                        Math.max(500, Math.min(15000, it.optInt("ttl_ms", 3000))),
                        box));
            }
        }
        return new StepResult(status, tripped, elapsedUs, memoryBytes, error, intents);
    }

    /** Translate a verified sandbox CueIntent into SenseField's standard CueRequest. */
    static CueRequest toCueRequest(String sessionId, String packId, CueIntent intent, long nowMs) {
        int channels = 0;
        if (intent.tone > 0) channels |= CueRequest.CHANNEL_TONE;
        if (!intent.text.isEmpty()) channels |= CueRequest.CHANNEL_SPEECH;
        if (intent.haptic > 0) channels |= CueRequest.CHANNEL_HAPTIC;
        if (intent.highlight != null) channels |= CueRequest.CHANNEL_VISUAL;
        if (channels == 0) channels = CueRequest.CHANNEL_TONE;

        CueRequest.Category category = "radar".equals(intent.kind)
                ? CueRequest.Category.NEAR_ZONE
                : CueRequest.Category.VISION_MEMORY;
        String eventKey = "pack:" + packId + ":" + intent.kind + ":" + intent.direction;
        String cueId = eventKey + ":" + nowMs;
        float pan = Float.isFinite(intent.pan) ? intent.pan
                : (intent.direction >= 1 && intent.direction <= 8
                ? (float) Math.cos((intent.direction - 1) * (Math.PI / 4.0)) : Float.NaN);
        float urgency = intent.priority >= 85 ? 2f : (intent.priority >= 65 ? 1f : 0.4f);

        return new CueRequest(
                sessionId,
                cueId,
                eventKey,
                "PACK_" + intent.kind.toUpperCase(java.util.Locale.ROOT),
                category,
                intent.priority,
                nowMs,
                nowMs + intent.ttlMs,
                channels,
                intent.tone,
                intent.direction,
                intent.haptic,
                intent.text.isEmpty() ? null : intent.text,
                pan,
                Float.NaN,
                urgency,
                -1,
                () -> true);
    }
}
