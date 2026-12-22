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
 * Steps native ROI state watchers and the pure sandboxed Lua 5.4.7 rule engine, then
 * routes resulting CueIntents through SenseField's CueDispatcher and CuePlayer.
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

    private MediaProjection projection;
    private VirtualDisplay display;
    private ImageReader reader;
    private HandlerThread workerThread;
    private Handler workerHandler;
    private CuePlayer player;
    private CueDispatcher dispatcher;
    private final List<BoundWatcher> watchers = new ArrayList<>();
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
            lastStatusText = "正在运行：" + installed.manifest.name;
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

        player = new CuePlayer(this);
        CueSettings userSettings = new CueSettings(this);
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

            if (luaHandle != 0) {
                String rawJson = PackRuntimeBridge.nativeLuaStepJson(
                        luaHandle, now, width, height,
                        wIds, sIds, prevIds, labels, confs, changed, triggered,
                        new String[0], new String[0], new float[0], new boolean[0], new boolean[0]);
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
