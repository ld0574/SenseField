package com.openkhub.sensefield;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Pure-JVM validator and data model for SenseField .sfpack v1 capability packs.
 * Enforces read-only permissions, safe archive paths, wording hygiene, and
 * static Lua sandbox boundaries before any pack is installed or loaded.
 */
final class PackManifest {
    static final int SCHEMA_VERSION = 1;
    static final int CURRENT_ENGINE_VERSION = 1;
    static final int MAX_FILES = 64;
    static final long MAX_TOTAL_BYTES = 64L * 1024 * 1024;
    static final int MAX_LUA_BYTES = 64 * 1024;

    private static final Pattern PACK_ID = Pattern.compile("[a-z][a-z0-9-]{1,63}");
    private static final Pattern VERSION = Pattern.compile("[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}");
    private static final Pattern PKG_NAME = Pattern.compile("[a-zA-Z][a-zA-Z0-9_]*(\\.[a-zA-Z][a-zA-Z0-9_]*)+");
    private static final Pattern SHA256 = Pattern.compile("[0-9a-f]{64}");
    private static final Pattern SAFE_PART = Pattern.compile("[A-Za-z0-9][A-Za-z0-9._-]{0,127}");
    private static final Pattern ON_FRAME = Pattern.compile("\\bfunction\\s+on_frame\\s*\\(");
    private static final Pattern IDENTIFIER = Pattern.compile("(?<![.:A-Za-z0-9_])([A-Za-z_][A-Za-z0-9_]*)\\b");
    private static final Pattern STRING_DUMP = Pattern.compile("\\bstring\\s*\\.\\s*dump\\b");

    private static final Set<String> ALLOWED_PERMISSIONS = Collections.unmodifiableSet(
            new HashSet<>(Arrays.asList("media_projection", "overlay", "vibrate")));
    private static final Set<String> ALLOWED_PRIMITIVES = Collections.unmodifiableSet(
            new HashSet<>(Arrays.asList("yolox_detect", "roi_state", "roi_ocr")));
    private static final Set<String> ALLOWED_ORIENTATIONS = Collections.unmodifiableSet(
            new HashSet<>(Arrays.asList("landscape", "portrait", "any")));
    private static final Set<String> FORBIDDEN_LUA = Collections.unmodifiableSet(
            new HashSet<>(Arrays.asList(
                    "io", "os", "package", "debug", "coroutine", "require",
                    "dofile", "loadfile", "load", "loadstring", "getmetatable",
                    "setmetatable", "rawget", "rawset", "rawequal", "rawlen",
                    "collectgarbage", "_G", "_ENV", "setfenv", "getfenv", "ffi")));

    enum TrustTier {
        OFFICIAL("official", "官方认证", 0),
        COMMUNITY_BETA("community_beta", "社区测试", 1),
        LOCAL_SELF_TEST("local_self_test", "本地自测", 2);

        final String wire;
        final String label;
        final int rank;

        TrustTier(String wire, String label, int rank) {
            this.wire = wire;
            this.label = label;
            this.rank = rank;
        }

        static TrustTier parse(String raw) {
            for (TrustTier tier : values()) {
                if (tier.wire.equals(raw)) return tier;
            }
            throw new IllegalArgumentException("unsupported_trust_tier");
        }
    }

    static final class SampleCue {
        final String text;
        final int direction;
        final int haptic;
        final int tone;

        SampleCue(String text, int direction, int haptic, int tone) {
            this.text = text;
            this.direction = Math.max(0, Math.min(8, direction));
            this.haptic = Math.max(0, Math.min(3, haptic));
            this.tone = Math.max(0, Math.min(3, tone));
        }
    }

    static final class FileEntry {
        final String path;
        final long bytes;
        final String sha256;

        FileEntry(String path, long bytes, String sha256) {
            this.path = path;
            this.bytes = bytes;
            this.sha256 = sha256;
        }
    }

    final String packId;
    final String version;
    final String name;
    final String gameName;
    final List<String> targetPackages;
    final String orientation;
    final String summary;
    final String author;
    final TrustTier trustTier;
    final int minEngineVersion;
    final List<String> primitives;
    final List<String> permissions;
    final List<SampleCue> sampleCues;
    final long totalBytes;
    final long archiveBytes;
    final String archiveSha256;
    final String archiveUrl;

    PackManifest(String packId, String version, String name, String gameName,
                 List<String> targetPackages, String orientation, String summary,
                 String author, TrustTier trustTier, int minEngineVersion,
                 List<String> primitives, List<String> permissions,
                 List<SampleCue> sampleCues, long totalBytes, long archiveBytes,
                 String archiveSha256, String archiveUrl) {
        this.packId = packId;
        this.version = version;
        this.name = name;
        this.gameName = gameName;
        this.targetPackages = Collections.unmodifiableList(new ArrayList<>(targetPackages));
        this.orientation = orientation;
        this.summary = summary;
        this.author = author;
        this.trustTier = trustTier;
        this.minEngineVersion = minEngineVersion;
        this.primitives = Collections.unmodifiableList(new ArrayList<>(primitives));
        this.permissions = Collections.unmodifiableList(new ArrayList<>(permissions));
        this.sampleCues = Collections.unmodifiableList(new ArrayList<>(sampleCues));
        this.totalBytes = totalBytes;
        this.archiveBytes = archiveBytes;
        this.archiveSha256 = archiveSha256;
        this.archiveUrl = archiveUrl;
    }

    PackManifest withTrustTier(TrustTier overridden) {
        return new PackManifest(packId, version, name, gameName, targetPackages, orientation,
                summary, author, overridden, minEngineVersion, primitives, permissions,
                sampleCues, totalBytes, archiveBytes, archiveSha256, archiveUrl);
    }

    boolean matchesAnyInstalled(Set<String> installedPackages) {
        if (installedPackages == null || installedPackages.isEmpty()) return false;
        for (String pkg : targetPackages) {
            if (installedPackages.contains(pkg)) return true;
        }
        return false;
    }

    boolean isEngineCompatible() {
        return minEngineVersion <= CURRENT_ENGINE_VERSION;
    }

    static boolean isSafeRelPath(String rel) {
        if (rel == null || rel.isEmpty() || rel.startsWith("/") || rel.contains("\\")) return false;
        String[] parts = rel.split("/", -1);
        if (parts.length < 1 || parts.length > 4) return false;
        for (String part : parts) {
            if (part.isEmpty() || ".".equals(part) || "..".equals(part) || !SAFE_PART.matcher(part).matches()) {
                return false;
            }
        }
        return true;
    }

    static PackManifest parsePackJson(JSONObject data, boolean catalogItem) throws JSONException {
        if (!catalogItem && data.optInt("schema_version", -1) != SCHEMA_VERSION) {
            throw new IllegalArgumentException("pack_schema_version");
        }
        String packId = data.getString("pack_id");
        String version = data.getString("version");
        if (!PACK_ID.matcher(packId).matches() || !VERSION.matcher(version).matches()) {
            throw new IllegalArgumentException("pack_identity");
        }
        String name = requireCleanText(data.getString("name"), 64, "pack_name");
        String gameName = requireCleanText(data.getString("game_name"), 64, "pack_game_name");
        String summary = requireCleanText(data.getString("summary"), 240, "pack_summary");
        String author = requireCleanText(data.getString("author"), 64, "pack_author");
        String orientation = data.getString("orientation");
        if (!ALLOWED_ORIENTATIONS.contains(orientation)) {
            throw new IllegalArgumentException("pack_orientation");
        }
        TrustTier tier = TrustTier.parse(data.getString("trust_tier"));
        int minEngine = data.getInt("min_engine_version");
        if (minEngine < 1 || minEngine > 1000) {
            throw new IllegalArgumentException("pack_min_engine");
        }

        JSONArray pkgsRaw = data.getJSONArray("target_packages");
        if (pkgsRaw.length() < 1 || pkgsRaw.length() > 16) {
            throw new IllegalArgumentException("pack_target_packages");
        }
        List<String> targetPackages = new ArrayList<>();
        for (int i = 0; i < pkgsRaw.length(); i++) {
            String pkg = pkgsRaw.getString(i);
            if (!PKG_NAME.matcher(pkg).matches()) throw new IllegalArgumentException("pack_package_name");
            targetPackages.add(pkg);
        }

        JSONArray primRaw = data.getJSONArray("primitives");
        if (primRaw.length() < 1) throw new IllegalArgumentException("pack_primitives");
        List<String> primitives = new ArrayList<>();
        for (int i = 0; i < primRaw.length(); i++) {
            String p = primRaw.getString(i);
            if (!ALLOWED_PRIMITIVES.contains(p)) throw new IllegalArgumentException("pack_primitive");
            primitives.add(p);
        }

        JSONArray permRaw = data.getJSONArray("permissions");
        List<String> permissions = new ArrayList<>();
        boolean hasCapture = false;
        for (int i = 0; i < permRaw.length(); i++) {
            String perm = permRaw.getString(i);
            if (!ALLOWED_PERMISSIONS.contains(perm)) throw new IllegalArgumentException("pack_forbidden_permission");
            if ("media_projection".equals(perm)) hasCapture = true;
            permissions.add(perm);
        }
        if (!hasCapture) throw new IllegalArgumentException("pack_missing_projection_permission");

        List<SampleCue> samples = new ArrayList<>();
        JSONArray sampleRaw = data.optJSONArray("sample_cues");
        if (sampleRaw != null) {
            if (sampleRaw.length() > 8) throw new IllegalArgumentException("pack_sample_cues");
            for (int i = 0; i < sampleRaw.length(); i++) {
                JSONObject item = sampleRaw.getJSONObject(i);
                String text = requireCleanText(item.getString("text"), 96, "pack_sample_cue");
                samples.add(new SampleCue(
                        text,
                        item.optInt("direction", 0),
                        item.optInt("haptic", 1),
                        item.optInt("tone", 1)));
            }
        }

        long totalBytes = data.optLong("total_bytes", 0L);
        long archiveBytes = data.optLong("archive_bytes", totalBytes);
        String archiveSha = data.optString("archive_sha256", "");
        if (!archiveSha.isEmpty() && !SHA256.matcher(archiveSha).matches()) {
            throw new IllegalArgumentException("pack_archive_sha256");
        }
        String archiveUrl = data.optString("archive_url", "");
        return new PackManifest(packId, version, name, gameName, targetPackages, orientation,
                summary, author, tier, minEngine, primitives, permissions, samples,
                totalBytes, archiveBytes, archiveSha, archiveUrl);
    }

    static List<FileEntry> parseFileManifest(JSONObject manifest) throws JSONException {
        if (manifest.optInt("schema_version", -1) != SCHEMA_VERSION) {
            throw new IllegalArgumentException("manifest_schema");
        }
        JSONArray files = manifest.getJSONArray("files");
        if (files.length() < 2 || files.length() > MAX_FILES) {
            throw new IllegalArgumentException("manifest_file_count");
        }
        Set<String> seen = new HashSet<>();
        List<FileEntry> out = new ArrayList<>();
        long total = 0;
        for (int i = 0; i < files.length(); i++) {
            JSONObject item = files.getJSONObject(i);
            String path = item.getString("path");
            long bytes = item.getLong("bytes");
            String sha = item.getString("sha256");
            if (!isSafeRelPath(path) || "manifest.sha256".equals(path) || !seen.add(path)) {
                throw new IllegalArgumentException("manifest_path");
            }
            if (bytes < 0 || bytes > MAX_TOTAL_BYTES || !SHA256.matcher(sha).matches()) {
                throw new IllegalArgumentException("manifest_entry");
            }
            total += bytes;
            if (total > MAX_TOTAL_BYTES) throw new IllegalArgumentException("manifest_size");
            out.add(new FileEntry(path, bytes, sha));
        }
        return out;
    }

    /** Static Lua gate matching Python lua_gate.py before passing text to native Lua 5.4.7. */
    static List<String> auditLuaStatic(String source) {
        List<String> errors = new ArrayList<>();
        if (source == null || source.trim().isEmpty()) {
            errors.add("lua_empty");
            return errors;
        }
        if (source.length() > MAX_LUA_BYTES || source.indexOf('\0') >= 0 || source.startsWith("\u001bLua")) {
            errors.add("lua_format");
            return errors;
        }
        StringBuilder code = new StringBuilder();
        StringBuilder strings = new StringBuilder();
        int n = source.length();
        for (int i = 0; i < n; ) {
            char c = source.charAt(i);
            if (c == '-' && i + 1 < n && source.charAt(i + 1) == '-') {
                i += 2;
                int nl = source.indexOf('\n', i);
                i = nl < 0 ? n : nl + 1;
                code.append('\n');
                continue;
            }
            if (c == '"' || c == '\'') {
                char q = c;
                i++;
                strings.append('"');
                while (i < n) {
                    char ch = source.charAt(i++);
                    if (ch == '\\' && i < n) {
                        strings.append(source.charAt(i++));
                        continue;
                    }
                    if (ch == q) break;
                    strings.append(ch);
                }
                strings.append("\"\n");
                code.append(' ');
                continue;
            }
            code.append(c);
            i++;
        }
        String stripped = code.toString();
        if (!ON_FRAME.matcher(stripped).find()) {
            errors.add("lua_missing_on_frame");
        }
        Matcher m = IDENTIFIER.matcher(stripped);
        while (m.find()) {
            String ident = m.group(1);
            if (FORBIDDEN_LUA.contains(ident)) {
                errors.add("lua_forbidden:" + ident);
            }
        }
        if (STRING_DUMP.matcher(stripped).find()) {
            errors.add("lua_forbidden:string.dump");
        }
        List<WordingGuard.Hit> wordingHits = WordingGuard.checkText("rules.lua", strings.toString());
        if (!wordingHits.isEmpty()) {
            errors.add("lua_forbidden_wording");
        }
        return errors;
    }

    private static String requireCleanText(String raw, int maxLen, String code) {
        if (raw == null || raw.trim().isEmpty() || raw.length() > maxLen) {
            throw new IllegalArgumentException(code);
        }
        String escaped = raw.replace("\\", "\\\\").replace("\"", "\\\"");
        if (!WordingGuard.checkText(code, "return \"" + escaped + "\";").isEmpty()) {
            throw new IllegalArgumentException(code + "_wording");
        }
        return raw.trim();
    }
}
