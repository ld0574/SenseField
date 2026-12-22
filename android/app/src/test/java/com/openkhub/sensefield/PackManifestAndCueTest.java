package com.openkhub.sensefield;

import org.json.JSONArray;
import org.json.JSONObject;
import org.junit.Test;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.List;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertThrows;
import static org.junit.Assert.assertTrue;

public final class PackManifestAndCueTest {

    @Test public void rejectsForbiddenPermissionsAndUnsafePaths() throws Exception {
        JSONObject badPerm = new JSONObject()
                .put("schema_version", 1)
                .put("pack_id", "bad-perm")
                .put("version", "1.0.0")
                .put("name", "测试")
                .put("game_name", "测试游戏")
                .put("target_packages", new JSONArray().put("com.example.app"))
                .put("orientation", "landscape")
                .put("summary", "说明")
                .put("author", "作者")
                .put("trust_tier", "community_beta")
                .put("min_engine_version", 1)
                .put("primitives", new JSONArray().put("roi_state"))
                .put("permissions", new JSONArray().put("media_projection").put("write_memory"));
        assertThrows(IllegalArgumentException.class, () -> PackManifest.parsePackJson(badPerm, false));
        assertFalse(PackManifest.isSafeRelPath("../secret.txt"));
        assertFalse(PackManifest.isSafeRelPath("/etc/passwd"));
        assertTrue(PackManifest.isSafeRelPath("models/state.json"));
    }

    @Test public void luaStaticGateBlocksEscapesAndForbiddenWording() {
        assertTrue(PackManifest.auditLuaStatic("function on_frame(obs, state) return {} end").isEmpty());
        assertFalse(PackManifest.auditLuaStatic("function on_frame(obs, state) io.open('x') end").isEmpty());
        assertFalse(PackManifest.auditLuaStatic("function on_frame(obs, state) return string.dump(on_frame) end").isEmpty());
        String badWord = WordingGuard.BLACKLIST.get(1);
        assertFalse(PackManifest.auditLuaStatic(
                "function on_frame(obs, state) return {{ text = \"" + badWord + "\" }} end").isEmpty());
    }

    @Test public void translatesSandboxStepJsonIntoCueRequestAndFiltersForbiddenText() throws Exception {
        String forbidden = WordingGuard.BLACKLIST.get(0);
        String json = new JSONObject()
                .put("status", 0)
                .put("tripped", false)
                .put("elapsed_us", 180)
                .put("memory_bytes", 32768)
                .put("error", "")
                .put("intents", new JSONArray()
                        .put(new JSONObject()
                                .put("kind", "radar")
                                .put("text", "左上方有敌人")
                                .put("direction", 4)
                                .put("pan", -0.71)
                                .put("haptic", 2)
                                .put("tone", 2)
                                .put("priority", 88)
                                .put("cooldown_ms", 2500)
                                .put("ttl_ms", 2000)
                                .put("highlight", new JSONObject()
                                        .put("x", 0.1).put("y", 0.2).put("w", 0.3).put("h", 0.15).put("label", "警示区")))
                        .put(new JSONObject()
                                .put("kind", "state")
                                .put("text", forbidden)
                                .put("tone", 1)))
                .toString();

        PackRuntimeBridge.StepResult res = PackRuntimeBridge.parseStepJson(json);
        assertEquals(0, res.status);
        assertFalse(res.tripped);
        assertEquals("forbidden wording intent must be dropped", 1, res.intents.size());

        PackRuntimeBridge.CueIntent intent = res.intents.get(0);
        assertNotNull(intent.highlight);
        CueRequest req = PackRuntimeBridge.toCueRequest("s1", "hok-radar", intent, 5000L);
        assertEquals(CueRequest.Category.NEAR_ZONE, req.category);
        assertEquals("左上方有敌人", req.speech);
        assertEquals(7000L, req.expiresAtMs);
        assertTrue((req.requestedChannels & CueRequest.CHANNEL_SPEECH) != 0);
        assertTrue((req.requestedChannels & CueRequest.CHANNEL_VISUAL) != 0);
        assertEquals(-0.71f, req.pan, 0.01f);
    }

    @Test public void allNewPlatformFilesPassReadOnlyAndWordingGuards() throws Exception {
        File dir = new File("src/main/java/com/openkhub/sensefield");
        if (!dir.isDirectory()) dir = new File("android/app/src/main/java/com/openkhub/sensefield");
        assertTrue("source dir must exist", dir.isDirectory());
        List<String> files = Arrays.asList(
                "PackManifest.java",
                "GamePackStore.java",
                "PackRuntimeBridge.java",
                "PackHighlightOverlay.java",
                "PackAssistActivity.java",
                "PackLiveService.java",
                "CapabilityStoreActivity.java",
                "GameSelectionActivity.java");
        for (String name : files) {
            List<String> lines = Files.readAllLines(new File(dir, name).toPath(), StandardCharsets.UTF_8);
            assertEquals("ReadOnlyGuard hits in " + name, 0, ReadOnlyGuard.scan(name, lines).size());
            assertEquals("WordingGuard hits in " + name, 0, WordingGuard.check(name, lines).size());
        }
    }

    @Test public void parsesNativeOcrAndDetectionPayloadsSafely() {
        PackRuntimeBridge.OcrRead r = PackRuntimeBridge.parseOcrRead("875|3-6");
        assertEquals(0.875f, r.confidence, 0.001f);
        assertEquals("3-6", r.text);

        PackRuntimeBridge.OcrGateResult g = PackRuntimeBridge.parseOcrGateSubmit("1|1|920|50");
        assertTrue(g.changed);
        assertTrue(g.triggered);
        assertEquals(0.920f, g.confidence, 0.001f);
        assertEquals("50", g.text);

        List<PackRuntimeBridge.DetectionResult> dets = PackRuntimeBridge.parseDetectionsJson(
                "[{\"label\":\"enemy\",\"class_id\":0,\"confidence\":0.88,"
                        + "\"x\":0.1,\"y\":0.2,\"w\":0.05,\"h\":0.05,"
                        + "\"sector\":4,\"pan\":-0.7,\"distance\":0.21}]");
        assertEquals(1, dets.size());
        assertEquals("enemy", dets.get(0).label);
        assertEquals(4, dets.get(0).sector);
        assertEquals(-0.7f, dets.get(0).pan, 0.001f);
    }
}
