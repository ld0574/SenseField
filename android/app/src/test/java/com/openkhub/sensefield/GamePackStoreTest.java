package com.openkhub.sensefield;

import org.json.JSONArray;
import org.json.JSONObject;
import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertThrows;
import static org.junit.Assert.assertTrue;

public final class GamePackStoreTest {
    @Rule public TemporaryFolder temp = new TemporaryFolder();

    private static byte[] buildArchive(String packId, String version, String pkg, String trustTier,
                                       String luaSource, boolean corruptManifest) throws Exception {
        JSONObject pack = new JSONObject()
                .put("schema_version", 1)
                .put("pack_id", packId)
                .put("version", version)
                .put("name", "斗地主 · 轮次提醒")
                .put("game_name", "欢乐斗地主")
                .put("target_packages", new JSONArray().put(pkg))
                .put("orientation", "landscape")
                .put("summary", "监测轮次状态并语音提醒，由玩家自主操作。")
                .put("author", "听野团队")
                .put("trust_tier", trustTier)
                .put("min_engine_version", 1)
                .put("primitives", new JSONArray().put("roi_state").put("roi_ocr"))
                .put("permissions", new JSONArray().put("media_projection").put("vibrate"))
                .put("sample_cues", new JSONArray().put(new JSONObject().put("text", "轮到你出牌").put("direction", 0)));

        JSONObject pipeline = new JSONObject()
                .put("schema_version", 1)
                .put("rois", new JSONObject().put("turn_badge", new JSONArray().put(0.3).put(0.5).put(0.3).put(0.1)));

        Map<String, byte[]> files = new LinkedHashMap<>();
        files.put("pack.json", pack.toString().getBytes(StandardCharsets.UTF_8));
        files.put("pipeline.json", pipeline.toString().getBytes(StandardCharsets.UTF_8));
        if (luaSource != null) {
            files.put("rules.lua", luaSource.getBytes(StandardCharsets.UTF_8));
        }

        JSONArray manifestEntries = new JSONArray();
        for (Map.Entry<String, byte[]> entry : files.entrySet()) {
            String sha = GamePackStore.sha256(entry.getValue());
            if (corruptManifest && "pack.json".equals(entry.getKey())) {
                sha = "0000000000000000000000000000000000000000000000000000000000000000";
            }
            manifestEntries.put(new JSONObject()
                    .put("path", entry.getKey())
                    .put("bytes", entry.getValue().length)
                    .put("sha256", sha));
        }
        files.put("manifest.sha256", new JSONObject()
                .put("schema_version", 1)
                .put("files", manifestEntries)
                .toString()
                .getBytes(StandardCharsets.UTF_8));

        ByteArrayOutputStream out = new ByteArrayOutputStream();
        try (ZipOutputStream zos = new ZipOutputStream(out)) {
            for (Map.Entry<String, byte[]> entry : files.entrySet()) {
                zos.putNextEntry(new ZipEntry(entry.getKey()));
                zos.write(entry.getValue());
                zos.closeEntry();
            }
        }
        return out.toByteArray();
    }

    @Test public void installsVerifiesRollsBackAndUninstallsCleanly() throws Exception {
        File root = temp.newFolder();
        GamePackStore store = new GamePackStore(root);
        String validLua = "function on_frame(obs, state) return {} end\n";

        byte[] v1 = buildArchive("doudizhu-turn", "1.0.0", "com.qqgame.hlddz", "official", validLua, false);
        GamePackStore.InstalledPack installed = store.installArchiveBytes(v1, PackManifest.TrustTier.OFFICIAL);
        assertEquals("doudizhu-turn", installed.manifest.packId);
        assertEquals(PackManifest.TrustTier.OFFICIAL, installed.manifest.trustTier);
        assertTrue(installed.hasLuaRules);
        assertTrue(installed.file("rules.lua").isFile());

        // Corrupted v2 upgrade must fail and keep v1 active.
        byte[] badV2 = buildArchive("doudizhu-turn", "2.0.0", "com.qqgame.hlddz", "official", validLua, true);
        assertThrows(IOException.class, () -> store.installArchiveBytes(badV2, PackManifest.TrustTier.OFFICIAL));
        GamePackStore.InstalledPack active = store.findInstalled("doudizhu-turn");
        assertNotNull(active);
        assertEquals("1.0.0", active.manifest.version);

        assertTrue(store.uninstall("doudizhu-turn"));
        assertNull(store.findInstalled("doudizhu-turn"));
    }

    @Test public void sideloadAlwaysForcesLocalSelfTestTierAndRejectsMaliciousLua() throws Exception {
        File root = temp.newFolder();
        GamePackStore store = new GamePackStore(root);

        // Even if pack.json claims official, local sideload forces LOCAL_SELF_TEST.
        byte[] claimedOfficial = buildArchive(
                "my-local-pack", "0.1.0", "com.example.game", "official",
                "function on_frame(obs, state) return {} end\n", false);
        GamePackStore.InstalledPack local = store.installLocalSelfTest(new ByteArrayInputStream(claimedOfficial));
        assertEquals(PackManifest.TrustTier.LOCAL_SELF_TEST, local.manifest.trustTier);

        // Malicious os.execute in rules.lua is rejected before installation.
        byte[] malicious = buildArchive(
                "bad-lua-pack", "0.1.0", "com.example.game", "community_beta",
                "function on_frame(obs, state) os.execute('id') return {} end\n", false);
        assertThrows(IOException.class, () -> store.installLocalSelfTest(new ByteArrayInputStream(malicious)));
        assertNull(store.findInstalled("bad-lua-pack"));
    }

    @Test public void rejectsArchivePathTraversal() throws Exception {
        File root = temp.newFolder();
        GamePackStore store = new GamePackStore(root);
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        try (ZipOutputStream zos = new ZipOutputStream(out)) {
            zos.putNextEntry(new ZipEntry("../evil.txt"));
            zos.write("nope".getBytes(StandardCharsets.UTF_8));
            zos.closeEntry();
        }
        assertThrows(IOException.class, () -> store.installLocalSelfTest(new ByteArrayInputStream(out.toByteArray())));
    }

    @Test public void catalogSortPinsInstalledGamesThenOfficialFirst() throws Exception {
        String catalogJson = new JSONObject()
                .put("schema_version", 1)
                .put("packs", new JSONArray()
                        .put(catalogEntry("beta-uninstalled", "社区棋牌", "com.uninstalled.beta", "community_beta"))
                        .put(catalogEntry("official-uninstalled", "官方策略", "com.uninstalled.official", "official"))
                        .put(catalogEntry("beta-installed", "本机已装社区", "com.qqgame.hlddz", "community_beta"))
                        .put(catalogEntry("official-installed", "本机已装官方", "com.tencent.tmgp.sgame", "official")))
                .toString();

        List<PackManifest> parsed = GamePackStore.parseCatalogJson(catalogJson);
        assertEquals(4, parsed.size());

        Set<String> onPhone = new HashSet<>(Arrays.asList("com.qqgame.hlddz", "com.tencent.tmgp.sgame"));
        List<PackManifest> sorted = GamePackStore.sortCatalogForDevice(parsed, onPhone);
        assertEquals("official-installed", sorted.get(0).packId);
        assertEquals("beta-installed", sorted.get(1).packId);
        assertEquals("official-uninstalled", sorted.get(2).packId);
        assertEquals("beta-uninstalled", sorted.get(3).packId);
        assertFalse(sorted.get(3).matchesAnyInstalled(onPhone));
    }

    private static JSONObject catalogEntry(String id, String game, String pkg, String tier) throws Exception {
        return new JSONObject()
                .put("pack_id", id)
                .put("version", "1.0.0")
                .put("name", game + " 辅助")
                .put("game_name", game)
                .put("target_packages", new JSONArray().put(pkg))
                .put("orientation", "landscape")
                .put("summary", "仅读取可见画面并提供声音提醒。")
                .put("author", "听野")
                .put("trust_tier", tier)
                .put("min_engine_version", 1)
                .put("primitives", new JSONArray().put("roi_state"))
                .put("permissions", new JSONArray().put("media_projection"))
                .put("sample_cues", new JSONArray().put(new JSONObject().put("text", "状态变化")));
    }
}
