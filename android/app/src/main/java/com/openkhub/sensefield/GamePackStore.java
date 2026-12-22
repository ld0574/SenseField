package com.openkhub.sensefield;

import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.TimeUnit;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

import okhttp3.MediaType;
import okhttp3.OkHttpClient;
import okhttp3.Request;
import okhttp3.RequestBody;
import okhttp3.Response;

/**
 * Dynamic Capability Store persistence, archive verification, rollback-safe
 * installation, sideloading for creator self-test packs, and device-aware sorting.
 */
final class GamePackStore {
    interface Progress { void update(int percent); }

    static final class InstalledPack {
        final PackManifest manifest;
        final File directory;
        final boolean hasLuaRules;

        InstalledPack(PackManifest manifest, File directory, boolean hasLuaRules) {
            this.manifest = manifest;
            this.directory = directory;
            this.hasLuaRules = hasLuaRules;
        }

        File file(String relPath) throws IOException {
            if (!PackManifest.isSafeRelPath(relPath)) throw new IOException("pack_unsafe_path");
            File target = new File(directory, relPath).getCanonicalFile();
            File base = directory.getCanonicalFile();
            if (!target.getPath().startsWith(base.getPath() + File.separator) || !target.isFile()) {
                throw new IOException("pack_file_missing");
            }
            return target;
        }
    }

    private final File root;
    private final OkHttpClient client = new OkHttpClient.Builder()
            .followRedirects(false)
            .followSslRedirects(false)
            .connectTimeout(10, TimeUnit.SECONDS)
            .readTimeout(30, TimeUnit.SECONDS)
            .callTimeout(120, TimeUnit.SECONDS)
            .build();

    GamePackStore(File root) {
        this.root = root;
    }

    static GamePackStore open(Context context) {
        return new GamePackStore(new File(context.getNoBackupFilesDir(), "game-packs"));
    }

    /** Installed games on this phone are pinned first, then official before community_beta. */
    static List<PackManifest> sortCatalogForDevice(List<PackManifest> catalog, Set<String> installedPackages) {
        List<PackManifest> sorted = new ArrayList<>(catalog);
        sorted.sort(Comparator
                .comparing((PackManifest p) -> p.matchesAnyInstalled(installedPackages) ? 0 : 1)
                .thenComparingInt(p -> p.trustTier.rank)
                .thenComparing(p -> p.gameName)
                .thenComparing(p -> p.packId));
        return sorted;
    }

    static Set<String> queryInstalledLauncherPackages(Context context) {
        Set<String> result = new HashSet<>();
        try {
            PackageManager pm = context.getPackageManager();
            Intent main = new Intent(Intent.ACTION_MAIN);
            main.addCategory(Intent.CATEGORY_LAUNCHER);
            List<ResolveInfo> resolved = pm.queryIntentActivities(main, 0);
            for (ResolveInfo info : resolved) {
                if (info != null && info.activityInfo != null && info.activityInfo.packageName != null) {
                    result.add(info.activityInfo.packageName);
                }
            }
        } catch (RuntimeException ignored) {
            // Fall back cleanly if the platform restricts launcher queries.
        }
        return result;
    }

    static List<PackManifest> parseCatalogJson(String jsonText) throws JSONException {
        JSONObject root = new JSONObject(jsonText);
        if (root.optInt("schema_version", -1) != PackManifest.SCHEMA_VERSION) {
            throw new IllegalArgumentException("catalog_schema");
        }
        JSONArray array = root.getJSONArray("packs");
        List<PackManifest> out = new ArrayList<>();
        for (int i = 0; i < array.length(); i++) {
            try {
                out.add(PackManifest.parsePackJson(array.getJSONObject(i), true));
            } catch (IllegalArgumentException | JSONException ignored) {
                // Skip malformed catalog entry without breaking valid store items.
            }
        }
        return out;
    }

    List<PackManifest> fetchCatalog(Context context) throws IOException, JSONException {
        AssistantSettings settings = AssistantSettings.from(context);
        if (!AssistantSettings.validEndpoint(settings.endpoint)) {
            throw new IOException("store_endpoint_invalid");
        }
        Request.Builder builder = new Request.Builder()
                .url(settings.endpoint + "/v1/store/catalog")
                .header("Accept", "application/json");
        if (!settings.token.isEmpty()) {
            builder.header("Authorization", "Bearer " + settings.token);
        }
        try (Response response = client.newCall(builder.build()).execute()) {
            if (!response.isSuccessful() || response.body() == null) {
                throw new IOException("store_http_" + response.code());
            }
            String text = new String(readBounded(response.body().byteStream(), 2 * 1024 * 1024),
                    StandardCharsets.UTF_8);
            return parseCatalogJson(text);
        }
    }

    InstalledPack downloadAndInstall(Context context, PackManifest remote, Progress progress) throws Exception {
        if (!remote.isEngineCompatible()) {
            throw new IOException("pack_engine_incompatible");
        }
        AssistantSettings settings = AssistantSettings.from(context);
        if (!AssistantSettings.validEndpoint(settings.endpoint)) {
            throw new IOException("store_endpoint_invalid");
        }
        String urlPath = remote.archiveUrl.isEmpty()
                ? "/v1/store/packs/" + remote.packId + "/" + remote.version + "/archive"
                : remote.archiveUrl;
        if (!urlPath.startsWith("/v1/store/packs/")) {
            throw new IOException("pack_archive_url_invalid");
        }
        Request.Builder builder = new Request.Builder()
                .url(settings.endpoint + urlPath)
                .header("Accept-Encoding", "identity");
        if (!settings.token.isEmpty()) {
            builder.header("Authorization", "Bearer " + settings.token);
        }
        try (Response response = client.newCall(builder.build()).execute()) {
            if (!response.isSuccessful() || response.body() == null) {
                throw new IOException("pack_download_http_" + response.code());
            }
            byte[] archiveBytes = readBounded(response.body().byteStream(), PackManifest.MAX_TOTAL_BYTES);
            if (progress != null) progress.update(60);
            if (!remote.archiveSha256.isEmpty() && !remote.archiveSha256.equals(sha256(archiveBytes))) {
                throw new IOException("pack_archive_checksum");
            }
            InstalledPack installed = installArchiveBytes(archiveBytes, remote.trustTier);
            if (progress != null) progress.update(100);
            return installed;
        }
    }

    /** Import a local creator self-test .sfpack archive; always tagged LOCAL_SELF_TEST. */
    InstalledPack installLocalSelfTest(InputStream archiveStream) throws Exception {
        byte[] bytes = readBounded(archiveStream, PackManifest.MAX_TOTAL_BYTES);
        return installArchiveBytes(bytes, PackManifest.TrustTier.LOCAL_SELF_TEST);
    }

    synchronized InstalledPack installArchiveBytes(byte[] zipBytes, PackManifest.TrustTier enforcedTier)
            throws Exception {
        Map<String, byte[]> files = readAndValidateArchive(zipBytes);
        byte[] packRaw = files.get("pack.json");
        byte[] pipelineRaw = files.get("pipeline.json");
        byte[] manifestRaw = files.get("manifest.sha256");
        if (packRaw == null || pipelineRaw == null || manifestRaw == null) {
            throw new IOException("pack_missing_required");
        }

        PackManifest parsed = PackManifest.parsePackJson(
                new JSONObject(new String(packRaw, StandardCharsets.UTF_8)), false);
        if (!parsed.isEngineCompatible()) {
            throw new IOException("pack_engine_incompatible");
        }
        if (enforcedTier != null) {
            parsed = parsed.withTrustTier(enforcedTier);
        }

        // Validate pipeline JSON parses cleanly.
        JSONObject pipeline = new JSONObject(new String(pipelineRaw, StandardCharsets.UTF_8));
        if (pipeline.optInt("schema_version", -1) != PackManifest.SCHEMA_VERSION) {
            throw new IOException("pack_pipeline_schema");
        }

        // Verify manifest.sha256 covers every non-manifest file exactly.
        List<PackManifest.FileEntry> entries = PackManifest.parseFileManifest(
                new JSONObject(new String(manifestRaw, StandardCharsets.UTF_8)));
        Set<String> expectedPaths = new HashSet<>();
        for (PackManifest.FileEntry e : entries) {
            expectedPaths.add(e.path);
            byte[] content = files.get(e.path);
            if (content == null || content.length != e.bytes || !e.sha256.equals(sha256(content))) {
                throw new IOException("pack_checksum_mismatch:" + e.path);
            }
        }
        Set<String> actualPaths = new HashSet<>(files.keySet());
        actualPaths.remove("manifest.sha256");
        if (!expectedPaths.equals(actualPaths)) {
            throw new IOException("pack_manifest_mismatch");
        }

        // Run static Lua gate if rules.lua is bundled.
        byte[] luaBytes = files.get("rules.lua");
        if (luaBytes != null) {
            List<String> luaErrors = PackManifest.auditLuaStatic(new String(luaBytes, StandardCharsets.UTF_8));
            if (!luaErrors.isEmpty()) {
                throw new IOException("pack_lua_rejected:" + luaErrors.get(0));
            }
        }

        // Atomic staging -> target install with rollback preservation of prior versions.
        File packRoot = new File(root, parsed.packId);
        if (!packRoot.isDirectory() && !packRoot.mkdirs()) {
            throw new IOException("pack_storage_dir");
        }
        File stage = new File(packRoot, parsed.version + ".staging");
        if (stage.exists()) deleteTree(stage);
        if (!stage.mkdirs()) throw new IOException("pack_stage_dir");

        try {
            for (Map.Entry<String, byte[]> entry : files.entrySet()) {
                File dest = new File(stage, entry.getKey());
                File parent = dest.getParentFile();
                if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
                    throw new IOException("pack_stage_subdir");
                }
                try (FileOutputStream out = new FileOutputStream(dest)) {
                    out.write(entry.getValue());
                    out.getFD().sync();
                }
            }
            // Persist trust-tier metadata alongside verified files.
            JSONObject state = new JSONObject()
                    .put("pack_id", parsed.packId)
                    .put("version", parsed.version)
                    .put("trust_tier", parsed.trustTier.wire)
                    .put("archive_sha256", sha256(zipBytes))
                    .put("total_bytes", zipBytes.length);
            File target = new File(packRoot, parsed.version);
            File backup = new File(packRoot, parsed.version + ".old");
            if (target.exists()) {
                if (backup.exists()) deleteTree(backup);
                Files.move(target.toPath(), backup.toPath(), StandardCopyOption.ATOMIC_MOVE);
            }
            try {
                Files.move(stage.toPath(), target.toPath(), StandardCopyOption.ATOMIC_MOVE);
                writeAtomically(new File(packRoot, "active.json"),
                        state.toString().getBytes(StandardCharsets.UTF_8));
                if (backup.exists()) deleteTree(backup);
            } catch (IOException moveError) {
                if (backup.exists() && !target.exists()) {
                    Files.move(backup.toPath(), target.toPath(), StandardCopyOption.ATOMIC_MOVE);
                }
                throw moveError;
            }
            return new InstalledPack(parsed, target, luaBytes != null);
        } catch (Exception failure) {
            if (stage.exists()) deleteTree(stage);
            throw failure;
        }
    }

    synchronized List<InstalledPack> listInstalled() {
        List<InstalledPack> out = new ArrayList<>();
        if (!root.isDirectory()) return out;
        File[] packDirs = root.listFiles();
        if (packDirs == null) return out;
        for (File packDir : packDirs) {
            if (!packDir.isDirectory()) continue;
            InstalledPack installed = readActivePack(packDir);
            if (installed != null) out.add(installed);
        }
        out.sort(Comparator.comparingInt((InstalledPack p) -> p.manifest.trustTier.rank)
                .thenComparing(p -> p.manifest.gameName));
        return out;
    }

    synchronized InstalledPack findInstalled(String packId) {
        if (packId == null || !PackManifest.isSafeRelPath(packId)) return null;
        return readActivePack(new File(root, packId));
    }

    synchronized boolean uninstall(String packId) throws IOException {
        if (packId == null || !PackManifest.isSafeRelPath(packId)) return false;
        File packDir = new File(root, packId);
        if (!packDir.exists()) return false;
        deleteTree(packDir);
        return true;
    }

    void submitWishlist(Context context, String gameName, String packageName, String notes) throws IOException {
        AssistantSettings settings = AssistantSettings.from(context);
        if (!AssistantSettings.validEndpoint(settings.endpoint)) throw new IOException("store_endpoint_invalid");
        try {
            JSONObject body = new JSONObject()
                    .put("game_name", gameName)
                    .put("package_name", packageName == null ? "" : packageName)
                    .put("notes", notes == null ? "" : notes);
            Request req = new Request.Builder()
                    .url(settings.endpoint + "/v1/store/wishlist")
                    .header("X-SenseField-Installation", settings.installationId)
                    .post(RequestBody.create(body.toString(), MediaType.get("application/json")))
                    .build();
            try (Response response = client.newCall(req).execute()) {
                if (!response.isSuccessful()) throw new IOException("wishlist_http_" + response.code());
            }
        } catch (JSONException error) {
            throw new IOException("wishlist_json", error);
        }
    }

    void submitReport(Context context, String packId, String version, String reason, String detail) throws IOException {
        AssistantSettings settings = AssistantSettings.from(context);
        if (!AssistantSettings.validEndpoint(settings.endpoint)) throw new IOException("store_endpoint_invalid");
        try {
            JSONObject body = new JSONObject()
                    .put("pack_id", packId)
                    .put("version", version)
                    .put("reason", reason)
                    .put("detail", detail == null ? "" : detail);
            Request req = new Request.Builder()
                    .url(settings.endpoint + "/v1/store/reports")
                    .header("X-SenseField-Installation", settings.installationId)
                    .post(RequestBody.create(body.toString(), MediaType.get("application/json")))
                    .build();
            try (Response response = client.newCall(req).execute()) {
                if (!response.isSuccessful()) throw new IOException("report_http_" + response.code());
            }
        } catch (JSONException error) {
            throw new IOException("report_json", error);
        }
    }

    private InstalledPack readActivePack(File packDir) {
        File activeFile = new File(packDir, "active.json");
        if (!activeFile.isFile()) return null;
        try {
            JSONObject state = new JSONObject(new String(Files.readAllBytes(activeFile.toPath()), StandardCharsets.UTF_8));
            String version = state.getString("version");
            PackManifest.TrustTier tier = PackManifest.TrustTier.parse(state.getString("trust_tier"));
            File versionDir = new File(packDir, version);
            File packJson = new File(versionDir, "pack.json");
            if (!packJson.isFile()) return null;
            PackManifest manifest = PackManifest.parsePackJson(
                    new JSONObject(new String(Files.readAllBytes(packJson.toPath()), StandardCharsets.UTF_8)), false)
                    .withTrustTier(tier);
            boolean hasLua = new File(versionDir, "rules.lua").isFile();
            return new InstalledPack(manifest, versionDir, hasLua);
        } catch (Exception ignored) {
            return null;
        }
    }

    private static Map<String, byte[]> readAndValidateArchive(byte[] zipBytes) throws IOException {
        Map<String, byte[]> files = new HashMap<>();
        long total = 0;
        try (ZipInputStream zis = new ZipInputStream(new java.io.ByteArrayInputStream(zipBytes))) {
            ZipEntry entry;
            while ((entry = zis.getNextEntry()) != null) {
                if (entry.isDirectory()) continue;
                String name = entry.getName();
                if (!PackManifest.isSafeRelPath(name)) {
                    throw new IOException("pack_unsafe_archive_path:" + name);
                }
                if (files.size() >= PackManifest.MAX_FILES + 1) {
                    throw new IOException("pack_too_many_files");
                }
                byte[] content = readBounded(zis, PackManifest.MAX_TOTAL_BYTES - total);
                total += content.length;
                if (files.put(name, content) != null) {
                    throw new IOException("pack_duplicate_entry:" + name);
                }
            }
        }
        return files;
    }

    private static void writeAtomically(File target, byte[] data) throws IOException {
        File tmp = new File(target.getParentFile(), target.getName() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(data);
            out.getFD().sync();
        }
        Files.move(tmp.toPath(), target.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
    }

    private static byte[] readBounded(InputStream in, long limit) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[16384];
        long total = 0;
        int n;
        while ((n = in.read(buf)) != -1) {
            total += n;
            if (total > limit) throw new IOException("pack_size_limit");
            out.write(buf, 0, n);
        }
        return out.toByteArray();
    }

    static String sha256(byte[] data) throws Exception {
        MessageDigest digest = MessageDigest.getInstance("SHA-256");
        byte[] raw = digest.digest(data);
        StringBuilder sb = new StringBuilder(64);
        for (byte b : raw) sb.append(String.format(Locale.ROOT, "%02x", b & 255));
        return sb.toString();
    }

    private static void deleteTree(File file) throws IOException {
        if (file.isDirectory() && !Files.isSymbolicLink(file.toPath())) {
            File[] children = file.listFiles();
            if (children != null) {
                for (File c : children) deleteTree(c);
            }
        }
        Files.deleteIfExists(file.toPath());
    }
}
