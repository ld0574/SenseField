package com.openkhub.sensefield;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.graphics.PixelFormat;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.Image;
import android.media.ImageReader;
import android.media.projection.MediaProjection;
import android.media.projection.MediaProjectionManager;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.os.SystemClock;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.WindowManager;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.UUID;

/**
 * Generic on-device live MediaProjection runner for any verified .sfpack capability pack.
 * Steps native ROI state watchers, native HUD/CRNN OCR watchers, and generic YOLOX-ncnn
 * detectors, evaluates the pure sandboxed Lua 5.4.7 rule engine, then routes CueIntents
 * through SenseField's CueDispatcher, CuePlayer, and optional non-touchable PackHighlightOverlay.
 */
public final class PackLiveService extends Service {
    private static final String TAG = "PackLive";
    static final String ACTION_START = "com.openkhub.sensefield.packlive.START";
    static final String ACTION_STOP = "com.openkhub.sensefield.packlive.STOP";
    static final String EXTRA_PACK_ID = "pack_id";
    static final String EXTRA_RESULT_CODE = "result_code";
    static final String EXTRA_DATA = "projection_data";

    private static final String CHANNEL_ID = "sensefield_pack_live";
    private static final int NOTIFICATION_ID = 3009;
    private static final long FRAME_INTERVAL_MS = 250L;

    private static volatile boolean running;
    private static volatile String activePackId = "";
    private static volatile String lastStatusText = "尚未开始";

    static boolean isRunning() { return running; }
    static String activePackId() { return activePackId; }
    static String lastStatusText() { return lastStatusText; }

    private static final class BoundWatcher {
        final String id;
        final long nativeHandle;
        final Map<Integer, String> stateLabels;
        final Map<Integer, String> stateSpeeches;

        BoundWatcher(String id, long nativeHandle,
                     Map<Integer, String> stateLabels, Map<Integer, String> stateSpeeches) {
            this.id = id;
            this.nativeHandle = nativeHandle;
            this.stateLabels = stateLabels;
            this.stateSpeeches = stateSpeeches;
        }
    }

    private static final class BoundOcrWatcher {
        final String id;
        final float rx, ry, rw, rh;
        final long gateHandle;
        final long crnnHandle;
        final int mode;
        final boolean allowDash;
        final boolean allowSymbols;
        final int maxChroma;
        final int minLuma;
        final byte[] customChars;
        final byte[] customPatches;
        final String speechTemplate;
        String lastText = "";
        float lastConfidence = 0f;

        BoundOcrWatcher(String id, float rx, float ry, float rw, float rh,
                        long gateHandle, long crnnHandle,
                        int mode, boolean allowDash, boolean allowSymbols, int maxChroma, int minLuma,
                        byte[] customChars, byte[] customPatches, String speechTemplate) {
            this.id = id;
            this.rx = rx;
            this.ry = ry;
            this.rw = rw;
            this.rh = rh;
            this.gateHandle = gateHandle;
            this.crnnHandle = crnnHandle;
            this.mode = mode;
            this.allowDash = allowDash;
            this.allowSymbols = allowSymbols;
            this.maxChroma = maxChroma;
            this.minLuma = minLuma;
            this.customChars = customChars;
            this.customPatches = customPatches;
            this.speechTemplate = speechTemplate == null ? "" : speechTemplate;
        }
    }

    private static final class BoundDetector {
        final String id;
        final long nativeHandle;

        BoundDetector(String id, long nativeHandle) {
            this.id = id;
            this.nativeHandle = nativeHandle;
        }
    }

    private MediaProjection projection;
    private VirtualDisplay display;
    private ImageReader reader;
    private HandlerThread workerThread;
    private Handler workerHandler;
    private CueSettings userSettings;
    private CuePlayer player;
    private CueDispatcher dispatcher;
    private PackHighlightOverlay highlightOverlay;
    private final List<BoundWatcher> watchers = new ArrayList<>();
    private final List<BoundOcrWatcher> ocrWatchers = new ArrayList<>();
    private final List<BoundDetector> detectors = new ArrayList<>();
    private long luaHandle;
    private String sessionId = "";
    private String currentPackId = "";
    private long lastFrameAtMs = -FRAME_INTERVAL_MS;
    private final Map<String, Long> cueCooldowns = new HashMap<>();

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        String action = intent == null ? ACTION_STOP : intent.getAction();
        if (intent == null || ACTION_STOP.equals(action)) {
            teardown("辅助已停止");
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelfResult(startId);
            return START_NOT_STICKY;
        }
        if (!ACTION_START.equals(action)) {
            if (!running) stopSelfResult(startId);
            return START_NOT_STICKY;
        }

        String packId = intent.getStringExtra(EXTRA_PACK_ID);
        Intent projectionData = intent.getParcelableExtra(EXTRA_DATA);
        int resultCode = intent.getIntExtra(EXTRA_RESULT_CODE, -1);
        if (packId == null || projectionData == null || CaptureService.isRunning() || Match3LiveService.isRunning()) {
            lastStatusText = "已有其他辅助在运行或缺少屏幕共享授权";
            stopSelfResult(startId);
            return START_NOT_STICKY;
        }

        teardown("正在启动能力包…");
        GamePackStore.InstalledPack installed = GamePackStore.open(this).findInstalled(packId);
        if (installed == null) {
            lastStatusText = "未找到已安装的能力包";
            stopSelfResult(startId);
            return START_NOT_STICKY;
        }

        try {
            ensureNotificationChannel();
            startForeground(NOTIFICATION_ID, buildNotification(installed.manifest),
                    ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION);
            MediaProjectionManager manager = (MediaProjectionManager) getSystemService(MEDIA_PROJECTION_SERVICE);
            MediaProjection proj = manager == null ? null : manager.getMediaProjection(resultCode, projectionData);
            if (proj == null) throw new IllegalStateException("MediaProjection unavailable");
            projection = proj;
            projection.registerCallback(new MediaProjection.Callback() {
                @Override public void onStop() {
                    teardown("屏幕共享已结束，等待重新授权");
                    stopForeground(STOP_FOREGROUND_REMOVE);
                    stopSelf();
                }
            }, null);

            setupRuntime(installed);
            startCaptureLoop();
            running = true;
            currentPackId = packId;
            activePackId = packId;
            sessionId = UUID.randomUUID().toString();
            lastStatusText = "正在运行：" + installed.manifest.name
                    + "（状态" + watchers.size() + " / OCR" + ocrWatchers.size() + " / 检测" + detectors.size() + "）";
        } catch (Throwable error) {
            Log.e(TAG, "PackLiveService start failed", error);
            teardown("启动未成功：" + (error.getMessage() == null ? "请重试" : error.getMessage()));
            stopForeground(STOP_FOREGROUND_REMOVE);
            stopSelfResult(startId);
        }
        return START_NOT_STICKY;
    }

    private void setupRuntime(GamePackStore.InstalledPack installed) throws Exception {
        PackRuntimeBridge.ensureNativeLoaded();
        File pipelineFile = installed.file("pipeline.json");
        JSONObject pipeline = new JSONObject(new String(Files.readAllBytes(pipelineFile.toPath()), StandardCharsets.UTF_8));
        JSONObject rois = pipeline.optJSONObject("rois");

        // 1. Bind ROI State Watchers
        JSONArray stateWatchers = pipeline.optJSONArray("state_watchers");
        if (rois != null && stateWatchers != null) {
            for (int i = 0; i < stateWatchers.length(); i++) {
                JSONObject sw = stateWatchers.getJSONObject(i);
                String watcherId = sw.optString("id", "state_" + i);
                JSONArray rect = rois.optJSONArray(sw.optString("roi", ""));
                JSONArray templates = sw.optJSONArray("templates");
                if (rect == null || rect.length() != 4 || templates == null || templates.length() == 0) continue;
                int count = Math.min(templates.length(), 64);
                int[] stateIds = new int[count];
                String[] labels = new String[count];
                long[] dhashes = new long[count];
                long[] masks = new long[count];
                byte[] lumaPacked = new byte[count * 64];
                byte[] chromaPacked = new byte[count * 32];
                Map<Integer, String> labelMap = new HashMap<>();
                Map<Integer, String> speechMap = new HashMap<>();
                for (int t = 0; t < count; t++) {
                    JSONObject tpl = templates.getJSONObject(t);
                    int sid = tpl.optInt("state_id", t + 1);
                    String lbl = tpl.optString("label", "state_" + sid);
                    stateIds[t] = sid;
                    labels[t] = lbl;
                    labelMap.put(sid, lbl);
                    speechMap.put(sid, tpl.optString("speech", lbl));
                    dhashes[t] = parseUnsignedHexLong(tpl.optString("dhash", "0"));
                    masks[t] = parseUnsignedHexLong(tpl.optString("active_mask", "0"));
                    JSONArray luma = tpl.optJSONArray("luma");
                    JSONArray chroma = tpl.optJSONArray("chroma");
                    if (luma != null && luma.length() == 64) {
                        for (int k = 0; k < 64; k++) lumaPacked[t * 64 + k] = (byte) luma.getInt(k);
                    }
                    if (chroma != null && chroma.length() == 32) {
                        for (int k = 0; k < 32; k++) chromaPacked[t * 32 + k] = (byte) chroma.getInt(k);
                    }
                }
                int triggerMode = "on_change".equals(sw.optString("trigger_mode")) ? 0
                        : "while_active".equals(sw.optString("trigger_mode")) ? 2 : 1;
                long handle = PackRuntimeBridge.nativeStateWatcherCreate(
                        (float) rect.getDouble(0), (float) rect.getDouble(1),
                        (float) rect.getDouble(2), (float) rect.getDouble(3),
                        sw.optInt("max_dhash_distance", 12),
                        (float) sw.optDouble("max_luma_mae", 0.18),
                        (float) sw.optDouble("max_chroma_mae", 0.18),
                        (float) sw.optDouble("min_margin", 0.04),
                        sw.optInt("confirm_frames", 2),
                        sw.optLong("cooldown_ms", 2000L),
                        triggerMode,
                        stateIds, labels, dhashes, masks, lumaPacked, chromaPacked);
                if (handle != 0) {
                    watchers.add(new BoundWatcher(watcherId, handle, labelMap, speechMap));
                }
            }
        }

        // 2. Bind OCR Watchers (pixel-change gate + built-in zero-weight HUD OCR or optional ncnn CRNN)
        JSONArray ocrArr = pipeline.optJSONArray("ocr_watchers");
        if (rois != null && ocrArr != null) {
            for (int i = 0; i < ocrArr.length() && ocrWatchers.size() < 16; i++) {
                JSONObject ow = ocrArr.getJSONObject(i);
                String watcherId = ow.optString("id", "ocr_" + i);
                JSONArray rect = rois.optJSONArray(ow.optString("roi", ""));
                if (rect == null || rect.length() != 4) continue;
                float rx = (float) rect.getDouble(0);
                float ry = (float) rect.getDouble(1);
                float rw = (float) rect.getDouble(2);
                float rh = (float) rect.getDouble(3);
                long gate = PackRuntimeBridge.nativeOcrGateCreate(
                        rx, ry, rw, rh,
                        Math.max(250L, ow.optLong("min_interval_ms", 500L)),
                        ow.optInt("min_dhash_diff", 3),
                        (float) ow.optDouble("min_luma_delta", 0.05),
                        Math.max(1, ow.optInt("confirm_frames", 1)),
                        ow.optLong("cooldown_ms", 1500L));
                if (gate == 0) continue;

                long crnn = 0;
                String paramRel = ow.optString("model_param", "").trim();
                String binRel = ow.optString("model_bin", "").trim();
                String dictRel = ow.optString("dict", "").trim();
                if (!paramRel.isEmpty() && !binRel.isEmpty() && !dictRel.isEmpty()) {
                    try {
                        File pf = installed.file(paramRel);
                        File bf = installed.file(binRel);
                        File df = installed.file(dictRel);
                        crnn = PackRuntimeBridge.nativeOcrCrnnCreate(
                                pf.getAbsolutePath(), bf.getAbsolutePath(), df.getAbsolutePath(),
                                ow.optInt("input_height", 48),
                                ow.optString("input_blob", "in0"),
                                ow.optString("output_blob", "out0"));
                    } catch (Exception ignored) {
                        Log.w(TAG, "Optional CRNN model absent for watcher " + watcherId + "; falling back to HUD OCR");
                    }
                }

                byte[] customChars = null;
                byte[] customPatches = null;
                JSONArray glyphs = ow.optJSONArray("glyph_templates");
                if (glyphs != null && glyphs.length() > 0) {
                    int gc = Math.min(glyphs.length(), 64);
                    customChars = new byte[gc];
                    customPatches = new byte[gc * 192];
                    int validCount = 0;
                    for (int g = 0; g < gc; g++) {
                        JSONObject item = glyphs.getJSONObject(g);
                        String ch = item.optString("ch", "");
                        JSONArray px = item.optJSONArray("pixels");
                        if (ch.length() == 1 && px != null && px.length() == 192) {
                            customChars[validCount] = (byte) ch.charAt(0);
                            for (int k = 0; k < 192; k++) customPatches[validCount * 192 + k] = (byte) px.getInt(k);
                            validCount++;
                        }
                    }
                    if (validCount == 0) {
                        customChars = null;
                        customPatches = null;
                    } else if (validCount < gc) {
                        byte[] trimmedChars = new byte[validCount];
                        byte[] trimmedPatches = new byte[validCount * 192];
                        System.arraycopy(customChars, 0, trimmedChars, 0, validCount);
                        System.arraycopy(customPatches, 0, trimmedPatches, 0, validCount * 192);
                        customChars = trimmedChars;
                        customPatches = trimmedPatches;
                    }
                }

                String modeName = ow.optString("mode", "bright_hud");
                int mode = "dark_on_light".equals(modeName) ? 1 : ("bright_any".equals(modeName) ? 2 : 0);
                ocrWatchers.add(new BoundOcrWatcher(
                        watcherId, rx, ry, rw, rh, gate, crnn,
                        mode,
                        ow.optBoolean("allow_dash", true),
                        ow.optBoolean("allow_symbols", false),
                        ow.optInt("max_chroma", 78),
                        ow.optInt("min_luma", 135),
                        customChars, customPatches,
                        ow.optString("speech_template", "")));
            }
        }

        // 3. Bind Generic YOLOX-ncnn Detectors (when model files are bundled in the pack)
        JSONArray detArr = pipeline.optJSONArray("detectors");
        if (rois != null && detArr != null) {
            for (int i = 0; i < detArr.length() && detectors.size() < 4; i++) {
                JSONObject d = detArr.getJSONObject(i);
                String detId = d.optString("id", "det_" + i);
                String paramRel = d.optString("model_param", "").trim();
                String binRel = d.optString("model_bin", "").trim();
                JSONArray rect = rois.optJSONArray(d.optString("roi", ""));
                JSONArray clsArr = d.optJSONArray("classes");
                if (paramRel.isEmpty() || binRel.isEmpty() || rect == null || rect.length() != 4
                        || clsArr == null || clsArr.length() == 0) continue;
                try {
                    File pf = installed.file(paramRel);
                    File bf = installed.file(binRel);
                    String[] classes = new String[clsArr.length()];
                    for (int c = 0; c < clsArr.length(); c++) classes[c] = clsArr.getString(c);
                    JSONArray dirRect = rois.optJSONArray(d.optString("direction_roi", ""));
                    boolean hasDir = dirRect != null && dirRect.length() == 4;
                    long handle = PackRuntimeBridge.nativeDetectorCreate(
                            pf.getAbsolutePath(), bf.getAbsolutePath(),
                            (float) rect.getDouble(0), (float) rect.getDouble(1),
                            (float) rect.getDouble(2), (float) rect.getDouble(3),
                            hasDir,
                            hasDir ? (float) dirRect.getDouble(0) : 0f,
                            hasDir ? (float) dirRect.getDouble(1) : 0f,
                            hasDir ? (float) dirRect.getDouble(2) : 0f,
                            hasDir ? (float) dirRect.getDouble(3) : 0f,
                            d.optInt("input_size", 320),
                            (float) d.optDouble("confidence", 0.55),
                            (float) d.optDouble("nms", 0.5),
                            classes);
                    if (handle != 0) detectors.add(new BoundDetector(detId, handle));
                } catch (Exception ignored) {
                    Log.w(TAG, "Detector weights unavailable for " + detId);
                }
            }
        }

        // 4. Bind Pure Sandboxed Lua 5.4.7 Rules
        if (installed.hasLuaRules) {
            String luaSource = new String(Files.readAllBytes(installed.file("rules.lua").toPath()), StandardCharsets.UTF_8);
            if (!PackManifest.auditLuaStatic(luaSource).isEmpty()) {
                throw new IllegalStateException("rules.lua 未通过静态安全检查");
            }
            luaHandle = PackRuntimeBridge.nativeLuaCreate(luaSource, 2 * 1024 * 1024, 50000, 5, 3);
            if (luaHandle == 0) {
                throw new IllegalStateException("沙盒加载 rules.lua 失败");
            }
        }

        // 5. Bind Audio/Haptic Dispatcher and optional non-touchable Highlight Overlay
        player = new CuePlayer(this);
        userSettings = new CueSettings(this);
        if (installed.manifest.permissions.contains("overlay")) {
            highlightOverlay = PackHighlightOverlay.createIfAllowed(this);
        }
        CueDispatcher.Policy policy = new CueDispatcher.Policy() {
            @Override public boolean categoryEnabled(CueRequest.Category category) { return true; }
            @Override public int enabledChannels() {
                return userSettings.enabledChannels()
                        & (CueRequest.CHANNEL_TONE | CueRequest.CHANNEL_SPEECH | CueRequest.CHANNEL_HAPTIC);
            }
            @Override public long dedupeWindowMs(CueRequest.Category category) { return 1200L; }
        };
        dispatcher = new CueDispatcher(player, policy, new CueDispatcher.Listener() {
            @Override public void onDispatch(CueRequest request, CueDispatcher.DispatchResult result) {}
            @Override public void onPlayback(CueRequest request, String channel, long atMs, String result) {}
        }, SystemClock::elapsedRealtime);
    }

    private void startCaptureLoop() {
        DisplayMetrics dm = new DisplayMetrics();
        WindowManager wm = getSystemService(WindowManager.class);
        if (wm != null && wm.getDefaultDisplay() != null) {
            wm.getDefaultDisplay().getRealMetrics(dm);
        }
        int width = Math.max(320, dm.widthPixels);
        int height = Math.max(240, dm.heightPixels);
        int density = Math.max(160, dm.densityDpi);

        workerThread = new HandlerThread("sensefield-pack-live");
        workerThread.start();
        workerHandler = new Handler(workerThread.getLooper());
        reader = ImageReader.newInstance(width, height, PixelFormat.RGBA_8888, 2);
        reader.setOnImageAvailableListener(this::onFrameAvailable, workerHandler);
        display = projection.createVirtualDisplay(
                "SenseFieldPackLive", width, height, density,
                DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR,
                reader.getSurface(), null, workerHandler);
    }

    private void onFrameAvailable(ImageReader imageReader) {
        try (Image image = imageReader.acquireLatestImage()) {
            if (image == null || !running) return;
            long now = SystemClock.elapsedRealtime();
            if (now - lastFrameAtMs < FRAME_INTERVAL_MS) return;
            lastFrameAtMs = now;

            Image.Plane plane = image.getPlanes()[0];
            ByteBuffer buffer = plane.getBuffer();
            int width = image.getWidth();
            int height = image.getHeight();
            int rowStride = plane.getRowStride();

            // Step 1: Generic YOLOX-ncnn Detectors
            List<PackRuntimeBridge.DetectionResult> allDets = new ArrayList<>();
            for (BoundDetector det : detectors) {
                String raw = PackRuntimeBridge.nativeDetectorStepJson(det.nativeHandle, buffer, width, height, rowStride);
                allDets.addAll(PackRuntimeBridge.parseDetectionsJson(raw));
            }
            int dn = Math.min(allDets.size(), 64);
            String[] detLabels = new String[dn];
            int[] detClassIds = new int[dn];
            float[] detConfs = new float[dn];
            float[] detBoxesFlat = new float[dn * 4];
            int[] detSectors = new int[dn];
            float[] detPans = new float[dn];
            float[] detDists = new float[dn];
            for (int i = 0; i < dn; i++) {
                PackRuntimeBridge.DetectionResult d = allDets.get(i);
                detLabels[i] = d.label;
                detClassIds[i] = d.classId;
                detConfs[i] = d.confidence;
                detBoxesFlat[i * 4] = d.x;
                detBoxesFlat[i * 4 + 1] = d.y;
                detBoxesFlat[i * 4 + 2] = d.w;
                detBoxesFlat[i * 4 + 3] = d.h;
                detSectors[i] = d.sector;
                detPans[i] = d.pan;
                detDists[i] = d.distance;
            }

            // Step 2: Native ROI State Watchers
            int n = watchers.size();
            String[] wIds = new String[n];
            int[] sIds = new int[n];
            int[] prevIds = new int[n];
            String[] labels = new String[n];
            float[] confs = new float[n];
            boolean[] changed = new boolean[n];
            boolean[] triggered = new boolean[n];
            for (int i = 0; i < n; i++) {
                BoundWatcher bw = watchers.get(i);
                wIds[i] = bw.id;
                int[] packed = PackRuntimeBridge.nativeStateWatcherStep(bw.nativeHandle, buffer, width, height, rowStride, now);
                if (packed != null && packed.length == 5) {
                    sIds[i] = packed[0];
                    prevIds[i] = packed[1];
                    confs[i] = packed[2] / 1000.0f;
                    changed[i] = packed[3] != 0;
                    triggered[i] = packed[4] != 0;
                    String lbl = bw.stateLabels.get(sIds[i]);
                    labels[i] = lbl == null ? "" : lbl;
                } else {
                    labels[i] = "";
                }
            }

            // Step 3: Native OCR Gate + Built-in HUD OCR or Optional ncnn CRNN OCR
            int on = ocrWatchers.size();
            String[] oIds = new String[on];
            String[] oTexts = new String[on];
            float[] oConfs = new float[on];
            boolean[] oChanged = new boolean[on];
            boolean[] oTriggered = new boolean[on];
            for (int i = 0; i < on; i++) {
                BoundOcrWatcher ow = ocrWatchers.get(i);
                oIds[i] = ow.id;
                boolean shouldRun = PackRuntimeBridge.nativeOcrGateShouldRun(
                        ow.gateHandle, buffer, width, height, rowStride, now);
                if (shouldRun) {
                    String rawRead = ow.crnnHandle != 0
                            ? PackRuntimeBridge.nativeOcrCrnnRun(
                                    ow.crnnHandle, buffer, width, height, rowStride, ow.rx, ow.ry, ow.rw, ow.rh)
                            : PackRuntimeBridge.nativeOcrReadHud(
                                    buffer, width, height, rowStride, ow.rx, ow.ry, ow.rw, ow.rh,
                                    ow.mode, ow.allowDash, ow.allowSymbols, ow.maxChroma, ow.minLuma,
                                    ow.customChars, ow.customPatches);
                    PackRuntimeBridge.OcrRead read = PackRuntimeBridge.parseOcrRead(rawRead);
                    PackRuntimeBridge.OcrGateResult gated = PackRuntimeBridge.parseOcrGateSubmit(
                            PackRuntimeBridge.nativeOcrGateSubmitText(ow.gateHandle, read.text, read.confidence, now));
                    ow.lastText = gated.text;
                    ow.lastConfidence = gated.confidence;
                    oTexts[i] = gated.text;
                    oConfs[i] = gated.confidence;
                    oChanged[i] = gated.changed;
                    oTriggered[i] = gated.triggered;
                } else {
                    oTexts[i] = ow.lastText;
                    oConfs[i] = ow.lastConfidence;
                    oChanged[i] = false;
                    oTriggered[i] = false;
                }
            }

            // Step 4: Evaluate Lua 5.4.7 Sandbox (or declarative fallback when no rules.lua)
            if (luaHandle != 0) {
                String rawJson = PackRuntimeBridge.nativeLuaStepJson(
                        luaHandle, now, width, height,
                        detLabels, detClassIds, detConfs, detBoxesFlat, detSectors, detPans, detDists,
                        wIds, sIds, prevIds, labels, confs, changed, triggered,
                        oIds, oTexts, oConfs, oChanged, oTriggered);
                PackRuntimeBridge.StepResult res = PackRuntimeBridge.parseStepJson(rawJson);
                if (res.tripped) {
                    lastStatusText = "当前能力包规则异常已自动暂停";
                    dispatchSafeNotice("当前能力包规则异常已暂停", now);
                    PackRuntimeBridge.nativeLuaDestroy(luaHandle);
                    luaHandle = 0;
                    return;
                }
                for (PackRuntimeBridge.CueIntent intent : res.intents) {
                    dispatchIntent(intent, now);
                }
            } else {
                for (int i = 0; i < n; i++) {
                    if (triggered[i] && sIds[i] > 0) {
                        String speech = watchers.get(i).stateSpeeches.get(sIds[i]);
                        if (speech != null && !speech.isEmpty()) {
                            PackRuntimeBridge.CueIntent intent = new PackRuntimeBridge.CueIntent(
                                    "state", speech, 0, Float.NaN, 2, 2, 75, 2000, 3000, null);
                            dispatchIntent(intent, now);
                        }
                    }
                }
                for (int i = 0; i < on; i++) {
                    if (oTriggered[i] && !oTexts[i].isEmpty()) {
                        String tpl = ocrWatchers.get(i).speechTemplate;
                        String speech = tpl.isEmpty() ? oTexts[i] : tpl.replace("{text}", oTexts[i]);
                        PackRuntimeBridge.CueIntent intent = new PackRuntimeBridge.CueIntent(
                                "ocr", speech, 0, Float.NaN, 1, 1, 70, 2000, 3000, null);
                        dispatchIntent(intent, now);
                    }
                }
            }
        } catch (Throwable error) {
            Log.w(TAG, "Frame step skipped", error);
        }
    }

    private void dispatchIntent(PackRuntimeBridge.CueIntent intent, long now) {
        if (dispatcher == null) return;
        String key = intent.kind + ":" + intent.direction + ":" + intent.text;
        Long prev = cueCooldowns.get(key);
        if (prev != null && now - prev < intent.cooldownMs) return;
        cueCooldowns.put(key, now);
        dispatcher.submit(PackRuntimeBridge.toCueRequest(sessionId, currentPackId, intent, now));
        if (intent.highlight != null && highlightOverlay != null && userSettings != null
                && (userSettings.enabledChannels() & CueRequest.CHANNEL_VISUAL) != 0) {
            highlightOverlay.show(intent.highlight, intent.ttlMs);
        }
    }

    private void dispatchSafeNotice(String text, long now) {
        if (dispatcher == null) return;
        PackRuntimeBridge.CueIntent notice = new PackRuntimeBridge.CueIntent(
                "system", text, 0, Float.NaN, 1, 1, 90, 2000, 4000, null);
        dispatcher.submit(PackRuntimeBridge.toCueRequest(sessionId, currentPackId, notice, now));
    }

    private void teardown(String statusText) {
        running = false;
        activePackId = "";
        lastStatusText = statusText;
        cueCooldowns.clear();
        if (display != null) { try { display.release(); } catch (RuntimeException ignored) {} display = null; }
        if (reader != null) { try { reader.close(); } catch (RuntimeException ignored) {} reader = null; }
        if (projection != null) { try { projection.stop(); } catch (RuntimeException ignored) {} projection = null; }
        if (workerThread != null) { workerThread.quitSafely(); workerThread = null; workerHandler = null; }
        if (luaHandle != 0) { PackRuntimeBridge.nativeLuaDestroy(luaHandle); luaHandle = 0; }
        for (BoundWatcher w : watchers) PackRuntimeBridge.nativeStateWatcherDestroy(w.nativeHandle);
        watchers.clear();
        for (BoundOcrWatcher ow : ocrWatchers) {
            if (ow.gateHandle != 0) PackRuntimeBridge.nativeOcrGateDestroy(ow.gateHandle);
            if (ow.crnnHandle != 0) PackRuntimeBridge.nativeOcrCrnnDestroy(ow.crnnHandle);
        }
        ocrWatchers.clear();
        for (BoundDetector d : detectors) {
            if (d.nativeHandle != 0) PackRuntimeBridge.nativeDetectorDestroy(d.nativeHandle);
        }
        detectors.clear();
        if (highlightOverlay != null) { try { highlightOverlay.close(); } catch (RuntimeException ignored) {} highlightOverlay = null; }
        if (dispatcher != null) { try { dispatcher.close(); } catch (Exception ignored) {} dispatcher = null; }
        if (player != null) { try { player.close(); } catch (RuntimeException ignored) {} player = null; }
    }

    private void ensureNotificationChannel() {
        NotificationManager nm = getSystemService(NotificationManager.class);
        if (nm != null && nm.getNotificationChannel(CHANNEL_ID) == null) {
            NotificationChannel ch = new NotificationChannel(CHANNEL_ID, "听野能力包辅助", NotificationManager.IMPORTANCE_LOW);
            nm.createNotificationChannel(ch);
        }
    }

    private Notification buildNotification(PackManifest manifest) {
        Intent stopIntent = new Intent(this, PackLiveService.class).setAction(ACTION_STOP);
        PendingIntent stopPending = PendingIntent.getService(
                this, 0, stopIntent, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        return new Notification.Builder(this, CHANNEL_ID)
                .setSmallIcon(R.mipmap.ic_launcher)
                .setContentTitle("听野正在辅助：" + manifest.gameName)
                .setContentText(manifest.name + "（" + manifest.trustTier.label + "）")
                .addAction(new Notification.Action.Builder(null, "停止辅助", stopPending).build())
                .setOngoing(true)
                .build();
    }

    private static long parseUnsignedHexLong(String hex) {
        try {
            return Long.parseUnsignedLong(hex == null ? "0" : hex.trim(), 16);
        } catch (NumberFormatException ignored) {
            return 0L;
        }
    }

    @Override public void onDestroy() {
        teardown("辅助已结束");
        super.onDestroy();
    }
}
