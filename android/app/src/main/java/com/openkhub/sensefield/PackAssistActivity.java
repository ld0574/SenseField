package com.openkhub.sensefield;

import android.app.AlertDialog;
import android.content.Intent;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.SystemClock;
import android.provider.Settings;
import android.view.View;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Low-vision accessible launcher & preview screen for any dynamically installed .sfpack.
 */
public final class PackAssistActivity extends UiActivity {
    static final String EXTRA_PACK_ID = "com.openkhub.sensefield.extra.PACK_ID";
    private static final int REQ_PACK_PROJECTION = 4201;

    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private GamePackStore store;
    private GamePackStore.InstalledPack installed;
    private TextView runtimeStatus;
    private Button startLiveBtn;
    private Button stopLiveBtn;
    private CuePlayer previewPlayer;

    @Override protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setVolumeControlStream(AudioManager.STREAM_MUSIC);
        UiKit.configureWindow(this);
        store = GamePackStore.open(this);

        String packId = getIntent().getStringExtra(EXTRA_PACK_ID);
        installed = store.findInstalled(packId);
        if (installed == null) {
            Toast.makeText(this, "未找到该能力包，请返回能力商店重新安装。", Toast.LENGTH_LONG).show();
            finish();
            return;
        }
        PackManifest m = installed.manifest;

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setFitsSystemWindows(true);
        scroll.setBackgroundColor(UiKit.PAGE);
        LinearLayout content = UiKit.page(this);
        scroll.addView(content);

        UiKit.pageHeader(this, content, m.gameName, m.name + " · v" + m.version);

        // Prominent trust tier notice for community/local packs.
        if (m.trustTier != PackManifest.TrustTier.OFFICIAL) {
            LinearLayout notice = UiKit.card(this);
            notice.setBackground(UiKit.shape(this, UiKit.PENDING_BG, UiKit.OUTLINE, 18));
            String msg = m.trustTier == PackManifest.TrustTier.LOCAL_SELF_TEST
                    ? "本地自测包：仅保存在你的手机上，未经公共商店审核。发现误报可随时停用或卸载。"
                    : "社区测试包：已通过自动安全门禁与人工快审，不同设备或游戏版本表现请结合实测确认。";
            UiKit.add(notice, UiKit.text(this, msg, UiKit.TEXT_HINT, UiKit.PENDING_TEXT, true), 0);
            UiKit.add(content, notice, UiKit.GAP_SECTION);
        }

        LinearLayout infoCard = UiKit.accentCard(this);
        UiKit.addSignatureLabel(infoCard, m.trustTier.label + " · " + m.author);
        UiKit.add(infoCard, UiKit.body(this, m.summary), 12);
        runtimeStatus = UiKit.text(this, "能力包已校验就绪（只读画面，离线运行）", UiKit.TEXT_HINT, UiKit.PRIMARY, true);
        runtimeStatus.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        UiKit.add(infoCard, runtimeStatus, 0);
        UiKit.add(content, infoCard, UiKit.GAP_SECTION);

        if (!m.sampleCues.isEmpty()) {
            Button previewBtn = UiKit.button(this, "试听典型提醒", UiKit.ButtonStyle.OUTLINED);
            previewBtn.setContentDescription("试听此能力包的典型语音和触觉提示");
            previewBtn.setOnClickListener(v -> previewSampleCue(m.sampleCues.get(0)));
            UiKit.add(content, previewBtn, UiKit.GAP_CONTROL);
        }

        ReminderSampleGrid liveActions = new ReminderSampleGrid(this, 2, false, 20).fillRow();
        startLiveBtn = UiKit.button(this, "开始实时辅助", UiKit.ButtonStyle.FILLED);
        startLiveBtn.setMinHeight(UiKit.dp(this, 64));
        startLiveBtn.setOnClickListener(v -> requestLiveProjection());
        stopLiveBtn = UiKit.button(this, "停止辅助", UiKit.ButtonStyle.OUTLINED);
        stopLiveBtn.setMinHeight(UiKit.dp(this, 64));
        stopLiveBtn.setOnClickListener(v -> {
            startService(new Intent(this, PackLiveService.class).setAction(PackLiveService.ACTION_STOP));
            refreshLiveButtons();
        });
        liveActions.addView(startLiveBtn);
        liveActions.addView(stopLiveBtn);
        UiKit.add(content, liveActions, UiKit.GAP_CONTROL);

        if (installed.hasLuaRules) {
            Button selfCheckBtn = UiKit.button(this, "运行沙盒规则自检", UiKit.ButtonStyle.OUTLINED);
            selfCheckBtn.setOnClickListener(v -> runSandboxSelfCheck());
            UiKit.add(content, selfCheckBtn, UiKit.GAP_CONTROL);
        }

        if (m.permissions.contains("overlay") && !Settings.canDrawOverlays(this)) {
            Button overlayBtn = UiKit.button(this, "开启悬浮高亮权限（可选）", UiKit.ButtonStyle.OUTLINED);
            overlayBtn.setOnClickListener(v -> {
                try {
                    startActivity(new Intent(Settings.ACTION_MANAGE_OVERLAY_PERMISSION,
                            Uri.parse("package:" + getPackageName())));
                } catch (RuntimeException ignored) {
                    Toast.makeText(this, "请在系统设置中开启悬浮窗权限；不开启仍可使用语音与触觉。", Toast.LENGTH_LONG).show();
                }
            });
            UiKit.add(content, overlayBtn, UiKit.GAP_CONTROL);
        }

        Button launchBtn = UiKit.button(this, "打开目标游戏", UiKit.ButtonStyle.OUTLINED);
        launchBtn.setOnClickListener(v -> launchTargetGame(m));
        UiKit.add(content, launchBtn, UiKit.GAP_CONTROL);

        Button reportBtn = UiKit.button(this, "反馈游戏改版或误报", UiKit.ButtonStyle.OUTLINED);
        reportBtn.setOnClickListener(v -> showReportDialog(m));
        UiKit.add(content, reportBtn, UiKit.GAP_CONTROL);

        Button removeBtn = UiKit.button(this, "卸载此能力包", UiKit.ButtonStyle.DANGER);
        removeBtn.setOnClickListener(v -> confirmUninstall(m));
        UiKit.add(content, removeBtn, 0);

        setContentView(scroll);
        refreshLiveButtons();
    }

    @Override protected void onResume() {
        super.onResume();
        refreshLiveButtons();
    }

    private void refreshLiveButtons() {
        if (installed == null || startLiveBtn == null || stopLiveBtn == null) return;
        boolean runningHere = PackLiveService.isRunning()
                && installed.manifest.packId.equals(PackLiveService.activePackId());
        startLiveBtn.setEnabled(!runningHere);
        stopLiveBtn.setEnabled(runningHere);
        if (runningHere) {
            UiKit.setTextIfChanged(runtimeStatus, PackLiveService.lastStatusText());
        }
    }

    private void requestLiveProjection() {
        if (CaptureService.isRunning() || Match3LiveService.isRunning()) {
            Toast.makeText(this, "请先停止当前正在运行的其他游戏辅助。", Toast.LENGTH_LONG).show();
            return;
        }
        android.media.projection.MediaProjectionManager manager =
                (android.media.projection.MediaProjectionManager) getSystemService(MEDIA_PROJECTION_SERVICE);
        if (manager == null) {
            Toast.makeText(this, "此设备暂不支持屏幕共享授权。", Toast.LENGTH_LONG).show();
            return;
        }
        startActivityForResult(manager.createScreenCaptureIntent(), REQ_PACK_PROJECTION);
    }

    @Override @SuppressWarnings("deprecation")
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQ_PACK_PROJECTION && resultCode == RESULT_OK && data != null && installed != null) {
            Intent start = new Intent(this, PackLiveService.class)
                    .setAction(PackLiveService.ACTION_START)
                    .putExtra(PackLiveService.EXTRA_PACK_ID, installed.manifest.packId)
                    .putExtra(PackLiveService.EXTRA_RESULT_CODE, resultCode)
                    .putExtra(PackLiveService.EXTRA_DATA, data);
            startForegroundService(start);
            UiKit.setTextIfChanged(runtimeStatus, "已授权屏幕共享，正在启动实时辅助…");
            launchTargetGame(installed.manifest);
            refreshLiveButtons();
        }
    }

    private void previewSampleCue(PackManifest.SampleCue sample) {
        stopPreview();
        try {
            previewPlayer = new CuePlayer(this);
            long now = SystemClock.elapsedRealtime();
            PackRuntimeBridge.CueIntent intent = new PackRuntimeBridge.CueIntent(
                    "preview", sample.text, sample.direction, Float.NaN,
                    sample.haptic, sample.tone, 70, 1000, 3000, null);
            CueRequest req = PackRuntimeBridge.toCueRequest("preview", installed.manifest.packId, intent, now);
            CueDispatcher.PlaybackCallback noop = new CueDispatcher.PlaybackCallback() {
                @Override public void onStarted(long atMs) {}
                @Override public void onFinished(long atMs, boolean success) {}
            };
            if (sample.tone > 0) previewPlayer.playTone(req, noop);
            if (sample.haptic > 0) previewPlayer.vibrate(req);
            if (sample.text != null && !sample.text.isEmpty()) previewPlayer.speak(req, true, noop);
            UiKit.setTextIfChanged(runtimeStatus, "示例提醒：" + sample.text);
        } catch (RuntimeException error) {
            UiKit.setTextIfChanged(runtimeStatus, "示例提醒：" + sample.text);
        }
    }

    private void runSandboxSelfCheck() {
        UiKit.setTextIfChanged(runtimeStatus, "正在纯沙盒 Lua 5.4 中执行规则自检…");
        worker.execute(() -> {
            String message;
            try {
                String source = new String(
                        Files.readAllBytes(installed.file("rules.lua").toPath()), StandardCharsets.UTF_8);
                if (!PackManifest.auditLuaStatic(source).isEmpty()) {
                    message = "静态安全检查未通过，已阻止运行。";
                } else {
                    PackRuntimeBridge.ensureNativeLoaded();
                    long handle = PackRuntimeBridge.nativeLuaCreate(source, 2 * 1024 * 1024, 50000, 5, 3);
                    if (handle == 0) {
                        message = "沙盒加载规则失败，请联系作者更新。";
                    } else {
                        try {
                            String raw = PackRuntimeBridge.nativeLuaStepJson(
                                    handle, 1000L, 1920, 1080,
                                    new String[0], new int[0], new float[0], new float[0],
                                    new int[0], new float[0], new float[0],
                                    new String[0], new int[0], new int[0], new String[0], new float[0],
                                    new boolean[0], new boolean[0],
                                    new String[0], new String[0], new float[0], new boolean[0], new boolean[0]);
                            PackRuntimeBridge.StepResult res = PackRuntimeBridge.parseStepJson(raw);
                            message = res.status == 0 && !res.tripped
                                    ? "沙盒规则自检通过（耗时 " + res.elapsedUs + " 微秒，内存 " + (res.memoryBytes / 1024) + " KB）。"
                                    : "沙盒规则自检异常：" + res.error;
                        } finally {
                            PackRuntimeBridge.nativeLuaDestroy(handle);
                        }
                    }
                }
            } catch (Throwable error) {
                message = "自检未完成：" + (error.getMessage() == null ? "环境不可用" : error.getMessage());
            }
            String finalMsg = message;
            runOnUiThread(() -> {
                if (!isDestroyed()) UiKit.setTextIfChanged(runtimeStatus, finalMsg);
            });
        });
    }

    private void launchTargetGame(PackManifest m) {
        for (String pkg : m.targetPackages) {
            Intent launch = getPackageManager().getLaunchIntentForPackage(pkg);
            if (launch != null) {
                startActivity(launch);
                return;
            }
        }
        Toast.makeText(this, "手机上尚未找到对应游戏，请确认已安装 " + m.gameName + "。", Toast.LENGTH_LONG).show();
    }

    private void showReportDialog(PackManifest m) {
        EditText detail = new EditText(this);
        UiKit.styleInput(detail);
        detail.setHint("例如：游戏更新后按钮位置变化、提示过多等");
        new AlertDialog.Builder(this)
                .setTitle("反馈适配异常")
                .setView(detail)
                .setPositiveButton("提交", (d, which) -> worker.execute(() -> {
                    try {
                        store.submitReport(getApplicationContext(), m.packId, m.version, "ui_changed",
                                detail.getText() == null ? "" : detail.getText().toString());
                        runOnUiThread(() -> Toast.makeText(this, "已提交反馈，感谢共建。", Toast.LENGTH_SHORT).show());
                    } catch (Exception err) {
                        runOnUiThread(() -> Toast.makeText(this, "提交失败，请检查网络连接。", Toast.LENGTH_LONG).show());
                    }
                }))
                .setNegativeButton("取消", null)
                .show();
    }

    private void confirmUninstall(PackManifest m) {
        new AlertDialog.Builder(this)
                .setTitle("卸载能力包")
                .setMessage("确认移除「" + m.name + "」的本地资源吗？之后可随时重新免费下载。")
                .setPositiveButton("确认卸载", (d, which) -> {
                    try {
                        store.uninstall(m.packId);
                        Toast.makeText(this, "已卸载 " + m.name, Toast.LENGTH_SHORT).show();
                        finish();
                    } catch (Exception err) {
                        Toast.makeText(this, "卸载失败，请稍后重试。", Toast.LENGTH_LONG).show();
                    }
                })
                .setNegativeButton("取消", null)
                .show();
    }

    private void stopPreview() {
        if (previewPlayer != null) {
            previewPlayer.stopSpeech();
            previewPlayer.cancelPendingTone();
            previewPlayer.cancelHaptics();
            previewPlayer.close();
            previewPlayer = null;
        }
    }

    @Override protected void onDestroy() {
        stopPreview();
        worker.shutdownNow();
        super.onDestroy();
    }
}
