package com.openkhub.sensefield;

import android.app.AlertDialog;
import android.content.Intent;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.View;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.InputStream;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Low-vision accessible Capability Store: single-column large cards, auto-pinning
 * games already installed on this phone, pre-install cue preview, local creator
 * self-test import, and login-free game wishlist.
 */
public final class CapabilityStoreActivity extends UiActivity {
    private static final int REQUEST_IMPORT_SFPACK = 4101;

    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private GamePackStore store;
    private TextView storeStatus;
    private LinearLayout cardList;
    private CuePlayer previewPlayer;

    @Override protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setVolumeControlStream(AudioManager.STREAM_MUSIC);
        UiKit.configureWindow(this);
        store = GamePackStore.open(this);

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setFitsSystemWindows(true);
        scroll.setBackgroundColor(UiKit.PAGE);
        LinearLayout content = UiKit.page(this);
        scroll.addView(content);

        UiKit.pageHeader(this, content, "能力商店", "免费免登录 · 下载后离线使用");
        UiKit.add(content, UiKit.hint(this,
                "已为你置顶本机安装的游戏能力包。官方认证已真机验收，社区测试由共创者提交并通过自动安全门禁。"), 16);

        storeStatus = UiKit.body(this, "正在读取能力商店目录…");
        storeStatus.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);
        UiKit.add(content, storeStatus, UiKit.GAP_CONTROL);

        Button refreshBtn = UiKit.button(this, "刷新商店目录", UiKit.ButtonStyle.OUTLINED);
        refreshBtn.setOnClickListener(v -> refreshStore());
        UiKit.add(content, refreshBtn, UiKit.GAP_CONTROL);

        Button importBtn = UiKit.button(this, "导入本地自测包（.sfpack）", UiKit.ButtonStyle.OUTLINED);
        importBtn.setContentDescription("从手机本地文件导入创作者自测能力包");
        importBtn.setOnClickListener(v -> openLocalPackPicker());
        UiKit.add(content, importBtn, UiKit.GAP_CONTROL);

        Button wishBtn = UiKit.button(this, "许愿适配我想玩的游戏", UiKit.ButtonStyle.TONAL);
        wishBtn.setOnClickListener(v -> showWishlistDialog());
        UiKit.add(content, wishBtn, UiKit.GAP_SECTION);

        cardList = UiKit.vertical(this);
        UiKit.spaceChildren(cardList, 16);
        UiKit.add(content, cardList, UiKit.GAP_SECTION);

        setContentView(scroll);
        refreshStore();
    }

    @Override protected void onResume() {
        super.onResume();
        refreshStore();
    }

    private void refreshStore() {
        UiKit.setTextIfChanged(storeStatus, "正在同步能力商店目录…");
        worker.execute(() -> {
            Set<String> installedApps = GamePackStore.queryInstalledLauncherPackages(getApplicationContext());
            List<GamePackStore.InstalledPack> localPacks = store.listInstalled();
            List<PackManifest> remoteCatalog = Collections.emptyList();
            String remoteError = null;
            try {
                remoteCatalog = store.fetchCatalog(getApplicationContext());
            } catch (Exception err) {
                remoteError = err.getMessage() == null ? "网络不可用" : err.getMessage();
            }
            List<PackManifest> sortedRemote = GamePackStore.sortCatalogForDevice(remoteCatalog, installedApps);
            String finalError = remoteError;
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                renderStore(sortedRemote, localPacks, installedApps, finalError);
            });
        });
    }

    private void renderStore(List<PackManifest> remoteCatalog,
                             List<GamePackStore.InstalledPack> localPacks,
                             Set<String> installedApps,
                             String remoteError) {
        cardList.removeAllViews();
        if (remoteError != null) {
            UiKit.setTextIfChanged(storeStatus, "暂未连上在线商店（" + remoteError
                    + "）；你仍可使用已安装的能力包或导入本地 .sfpack。");
        } else if (remoteCatalog.isEmpty()) {
            UiKit.setTextIfChanged(storeStatus, "在线商店暂无公开能力包；可导入本地自测包或提交心愿单。");
        } else {
            UiKit.setTextIfChanged(storeStatus, "已加载 " + remoteCatalog.size() + " 个能力包，本机已装游戏已优先展示。");
        }

        if (!localPacks.isEmpty()) {
            UiKit.add(cardList, UiKit.heading(this, "已安装的能力包"), 8);
            for (GamePackStore.InstalledPack installed : localPacks) {
                cardList.addView(buildPackCard(installed.manifest, installed,
                        installed.manifest.matchesAnyInstalled(installedApps)));
            }
        }

        if (!remoteCatalog.isEmpty()) {
            UiKit.add(cardList, UiKit.heading(this, "在线能力商店"), 8);
            for (PackManifest remote : remoteCatalog) {
                GamePackStore.InstalledPack local = store.findInstalled(remote.packId);
                cardList.addView(buildPackCard(remote, local, remote.matchesAnyInstalled(installedApps)));
            }
        }
    }

    private View buildPackCard(PackManifest pack, GamePackStore.InstalledPack installed, boolean gameInstalled) {
        LinearLayout card = UiKit.card(this);
        String badge = pack.trustTier.label + (gameInstalled ? " · 本机已装" : "");
        UiKit.add(card, UiKit.text(this, badge, 15,
                pack.trustTier == PackManifest.TrustTier.OFFICIAL ? UiKit.PRIMARY : UiKit.PENDING_TEXT, true), 4);
        UiKit.add(card, UiKit.heading(this, pack.name), 6);
        UiKit.add(card, UiKit.body(this, pack.summary), 8);
        String sizeKb = pack.archiveBytes > 0
                ? String.format(Locale.ROOT, "约 %.1f KB", pack.archiveBytes / 1024.0)
                : "轻量配置包";
        UiKit.add(card, UiKit.hint(this, pack.gameName + " · v" + pack.version + " · " + sizeKb + " · " + pack.author), 12);

        if (!pack.sampleCues.isEmpty()) {
            Button preview = UiKit.button(this, "装前试听提示", UiKit.ButtonStyle.OUTLINED);
            preview.setOnClickListener(v -> previewCue(pack, pack.sampleCues.get(0)));
            UiKit.add(card, preview, UiKit.GAP_CONTROL);
        }

        boolean sameVersion = installed != null && installed.manifest.version.equals(pack.version);
        if (sameVersion) {
            Button open = UiKit.button(this, "打开辅助", UiKit.ButtonStyle.FILLED);
            open.setOnClickListener(v -> startActivity(
                    new Intent(this, PackAssistActivity.class).putExtra(PackAssistActivity.EXTRA_PACK_ID, pack.packId)));
            UiKit.add(card, open, 0);
        } else {
            String actionLabel = installed == null ? "免费安装" : "更新到 v" + pack.version;
            Button install = UiKit.button(this, actionLabel, UiKit.ButtonStyle.FILLED);
            install.setOnClickListener(v -> downloadPack(pack, install));
            UiKit.add(card, install, 0);
        }
        return card;
    }

    private void previewCue(PackManifest pack, PackManifest.SampleCue sample) {
        stopPreview();
        try {
            previewPlayer = new CuePlayer(this);
            long now = SystemClock.elapsedRealtime();
            PackRuntimeBridge.CueIntent intent = new PackRuntimeBridge.CueIntent(
                    "preview", sample.text, sample.direction, Float.NaN,
                    sample.haptic, sample.tone, 60, 1000, 3000, null);
            CueRequest req = PackRuntimeBridge.toCueRequest("store-preview", pack.packId, intent, now);
            CueDispatcher.PlaybackCallback noop = new CueDispatcher.PlaybackCallback() {
                @Override public void onStarted(long atMs) {}
                @Override public void onFinished(long atMs, boolean success) {}
            };
            if (sample.tone > 0) previewPlayer.playTone(req, noop);
            if (sample.haptic > 0) previewPlayer.vibrate(req);
            if (sample.text != null && !sample.text.isEmpty()) previewPlayer.speak(req, true, noop);
        } catch (RuntimeException ignored) {
        }
        UiKit.setTextIfChanged(storeStatus, "试听「" + pack.gameName + "」：" + sample.text);
    }

    private void downloadPack(PackManifest pack, Button trigger) {
        trigger.setEnabled(false);
        trigger.setText("正在下载与校验…");
        worker.execute(() -> {
            try {
                store.downloadAndInstall(getApplicationContext(), pack, percent -> runOnUiThread(() -> {
                    if (!isDestroyed()) trigger.setText("正在安装 " + percent + "%");
                }));
                runOnUiThread(() -> {
                    if (isDestroyed()) return;
                    Toast.makeText(this, "已安装「" + pack.name + "」，可离线使用。", Toast.LENGTH_SHORT).show();
                    refreshStore();
                });
            } catch (Exception err) {
                runOnUiThread(() -> {
                    if (isDestroyed()) return;
                    trigger.setEnabled(true);
                    trigger.setText("重试安装");
                    Toast.makeText(this, "安装未完成：" + (err.getMessage() == null ? "请检查网络" : err.getMessage()),
                            Toast.LENGTH_LONG).show();
                });
            }
        });
    }

    private void openLocalPackPicker() {
        Intent pick = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        pick.addCategory(Intent.CATEGORY_OPENABLE);
        pick.setType("*/*");
        try {
            startActivityForResult(pick, REQUEST_IMPORT_SFPACK);
        } catch (RuntimeException unavailable) {
            Toast.makeText(this, "此设备没有可用的文件选择器。", Toast.LENGTH_LONG).show();
        }
    }

    @Override @SuppressWarnings("deprecation")
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQUEST_IMPORT_SFPACK && resultCode == RESULT_OK && data != null && data.getData() != null) {
            Uri uri = data.getData();
            UiKit.setTextIfChanged(storeStatus, "正在校验本地自测包…");
            worker.execute(() -> {
                try (InputStream in = getContentResolver().openInputStream(uri)) {
                    if (in == null) throw new java.io.IOException("file_unreadable");
                    GamePackStore.InstalledPack installed = store.installLocalSelfTest(in);
                    runOnUiThread(() -> {
                        if (isDestroyed()) return;
                        Toast.makeText(this, "已导入本地自测包：" + installed.manifest.name, Toast.LENGTH_LONG).show();
                        refreshStore();
                    });
                } catch (Exception err) {
                    runOnUiThread(() -> {
                        if (isDestroyed()) return;
                        Toast.makeText(this, "自测包校验未通过：" + (err.getMessage() == null ? "格式无效" : err.getMessage()),
                                Toast.LENGTH_LONG).show();
                        refreshStore();
                    });
                }
            });
        }
    }

    private void showWishlistDialog() {
        LinearLayout form = UiKit.vertical(this);
        int pad = UiKit.dp(this, 20);
        form.setPadding(pad, pad, pad, pad);
        EditText gameInput = new EditText(this);
        UiKit.styleInput(gameInput);
        gameInput.setHint("想适配的游戏名（例如：欢乐麻将）");
        EditText noteInput = new EditText(this);
        UiKit.styleInput(noteInput);
        noteInput.setHint("最希望语音提醒哪些画面信息（选填）");
        UiKit.add(form, gameInput, UiKit.GAP_CONTROL);
        UiKit.add(form, noteInput, 0);

        new AlertDialog.Builder(this)
                .setTitle("许愿适配新游戏（免登录）")
                .setView(form)
                .setPositiveButton("投票提交", (d, which) -> {
                    String game = gameInput.getText() == null ? "" : gameInput.getText().toString().trim();
                    String note = noteInput.getText() == null ? "" : noteInput.getText().toString().trim();
                    if (game.isEmpty()) {
                        Toast.makeText(this, "请先填写游戏名称。", Toast.LENGTH_SHORT).show();
                        return;
                    }
                    worker.execute(() -> {
                        try {
                            store.submitWishlist(getApplicationContext(), game, "", note);
                            runOnUiThread(() -> Toast.makeText(this, "已为「" + game + "」投票，感谢反馈。", Toast.LENGTH_LONG).show());
                        } catch (Exception err) {
                            runOnUiThread(() -> Toast.makeText(this, "暂未连上心愿单服务，请稍后重试。", Toast.LENGTH_LONG).show());
                        }
                    });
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
