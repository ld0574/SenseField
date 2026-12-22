"""Strict validation for SenseField .sfpack v1 capability packs."""

from __future__ import annotations

import hashlib
import json
import re
import zipfile
from dataclasses import dataclass, field
from pathlib import Path, PurePosixPath
from typing import Any

SFPACK_SCHEMA_VERSION = 1
TRUST_TIERS = ("local_self_test", "community_beta", "official")
PRIMITIVES = ("yolox_detect", "roi_state", "roi_ocr")
ORIENTATIONS = ("landscape", "portrait", "any")
ALLOWED_PERMISSIONS = frozenset({"media_projection", "overlay", "vibrate"})

PACK_ID_RE = re.compile(r"^[a-z][a-z0-9-]{1,63}$")
VERSION_RE = re.compile(r"^[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}$")
PACKAGE_NAME_RE = re.compile(r"^[a-zA-Z][a-zA-Z0-9_]*(\.[a-zA-Z][a-zA-Z0-9_]*)+$")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
SAFE_REL_PART_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$")

MAX_FILES_PER_PACK = 64
MAX_PACK_TOTAL_BYTES = 64 * 1024 * 1024
MAX_JSON_BYTES = 2 * 1024 * 1024
MAX_LUA_BYTES = 64 * 1024
MIN_OCR_INTERVAL_MS = 250

# Mirror WordingGuard.java's 11 forbidden execution/cheat phrases verbatim.
FORBIDDEN_WORDING_PHRASES: tuple[str, ...] = (
    "".join(("自", "动", "执", "行")),
    "".join(("自", "动", "点", "击")),
    "".join(("帮", "你", "点")),
    "".join(("代", "打")),
    "".join(("自", "动", "过", "关")),
    "".join(("自", "动", "连", "招")),
    "".join(("替", "你", "操", "作")),
    "".join(("胜", "率")),
    "".join(("上", "分")),
    "".join(("躺", "赢")),
    "".join(("代", "练")),
)


@dataclass(frozen=True)
class ValidationReport:
    ok: bool
    errors: tuple[str, ...] = field(default_factory=tuple)
    warnings: tuple[str, ...] = field(default_factory=tuple)
    pack_id: str | None = None
    version: str | None = None
    total_bytes: int = 0
    file_count: int = 0


def find_forbidden_wording(text: str) -> list[str]:
    if not isinstance(text, str) or not text:
        return []
    return [phrase for phrase in FORBIDDEN_WORDING_PHRASES if phrase in text]


def is_safe_pack_relpath(rel: str) -> bool:
    if not isinstance(rel, str) or not rel or rel.startswith("/") or "\\" in rel:
        return False
    parts = PurePosixPath(rel).parts
    if not parts or len(parts) > 4:
        return False
    for part in parts:
        if part in {".", ".."} or not SAFE_REL_PART_RE.fullmatch(part):
            return False
    return True


def _valid_rect(rect: Any) -> bool:
    if not isinstance(rect, list) or len(rect) != 4:
        return False
    if not all(isinstance(v, (int, float)) and not isinstance(v, bool) for v in rect):
        return False
    x, y, w, h = (float(v) for v in rect)
    return 0.0 <= x <= 1.0 and 0.0 <= y <= 1.0 and 0.0 < w <= 1.0 and 0.0 < h <= 1.0 and x + w <= 1.001 and y + h <= 1.001


def validate_pack_metadata(data: Any) -> list[str]:
    errors: list[str] = []
    if not isinstance(data, dict):
        return ["pack.json must be a JSON object"]
    if data.get("schema_version") != SFPACK_SCHEMA_VERSION:
        errors.append(f"pack.json schema_version must be {SFPACK_SCHEMA_VERSION}")
    pack_id = data.get("pack_id")
    if not isinstance(pack_id, str) or not PACK_ID_RE.fullmatch(pack_id):
        errors.append("pack.json pack_id must match [a-z][a-z0-9-]{1,63}")
    version = data.get("version")
    if not isinstance(version, str) or not VERSION_RE.fullmatch(version):
        errors.append("pack.json version is invalid")
    for field_name, max_len in (("name", 64), ("game_name", 64), ("summary", 240), ("author", 64)):
        val = data.get(field_name)
        if not isinstance(val, str) or not val.strip() or len(val) > max_len:
            errors.append(f"pack.json {field_name} must be a non-empty string <= {max_len} chars")
        else:
            hits = find_forbidden_wording(val)
            if hits:
                errors.append(f"pack.json {field_name} contains forbidden execution wording: {', '.join(hits)}")

    target_packages = data.get("target_packages")
    if not isinstance(target_packages, list) or not 1 <= len(target_packages) <= 16:
        errors.append("pack.json target_packages must list 1 to 16 Android package names")
    else:
        for pkg in target_packages:
            if not isinstance(pkg, str) or not PACKAGE_NAME_RE.fullmatch(pkg):
                errors.append(f"pack.json invalid Android package name: {pkg!r}")

    if data.get("orientation") not in ORIENTATIONS:
        errors.append(f"pack.json orientation must be one of {ORIENTATIONS}")
    if data.get("trust_tier") not in TRUST_TIERS:
        errors.append(f"pack.json trust_tier must be one of {TRUST_TIERS}")

    min_engine = data.get("min_engine_version")
    if type(min_engine) is not int or not 1 <= min_engine <= 1000:
        errors.append("pack.json min_engine_version must be an integer >= 1")

    primitives = data.get("primitives")
    if not isinstance(primitives, list) or not primitives:
        errors.append("pack.json primitives must declare at least one supported CV primitive")
    else:
        for p in primitives:
            if p not in PRIMITIVES:
                errors.append(f"pack.json unsupported primitive: {p!r}")

    permissions = data.get("permissions")
    if not isinstance(permissions, list) or "media_projection" not in permissions:
        errors.append("pack.json permissions must include media_projection")
    else:
        for perm in permissions:
            if perm not in ALLOWED_PERMISSIONS:
                errors.append(f"pack.json forbidden or unknown permission: {perm!r}")

    sample_cues = data.get("sample_cues", [])
    if not isinstance(sample_cues, list) or len(sample_cues) > 8:
        errors.append("pack.json sample_cues must be a list of at most 8 preview items")
    else:
        for idx, cue in enumerate(sample_cues):
            if not isinstance(cue, dict) or not isinstance(cue.get("text"), str) or not cue["text"].strip():
                errors.append(f"pack.json sample_cues[{idx}] requires non-empty text")
                continue
            hits = find_forbidden_wording(cue["text"])
            if hits:
                errors.append(f"pack.json sample_cues[{idx}] contains forbidden wording: {', '.join(hits)}")
    return errors


def validate_pipeline(data: Any) -> list[str]:
    errors: list[str] = []
    if not isinstance(data, dict):
        return ["pipeline.json must be a JSON object"]
    if data.get("schema_version") != SFPACK_SCHEMA_VERSION:
        errors.append(f"pipeline.json schema_version must be {SFPACK_SCHEMA_VERSION}")

    rois = data.get("rois")
    if not isinstance(rois, dict) or not rois:
        errors.append("pipeline.json rois must be a non-empty object")
        rois = {}
    else:
        for name, rect in rois.items():
            if not isinstance(name, str) or not SAFE_REL_PART_RE.fullmatch(name):
                errors.append(f"pipeline.json invalid ROI name: {name!r}")
            if not _valid_rect(rect):
                errors.append(f"pipeline.json invalid normalized ROI rect for {name!r}")

    detectors = data.get("detectors", [])
    if not isinstance(detectors, list) or len(detectors) > 4:
        errors.append("pipeline.json detectors must be a list of at most 4 items")
    else:
        for idx, det in enumerate(detectors):
            if not isinstance(det, dict):
                errors.append(f"pipeline.json detectors[{idx}] must be an object")
                continue
            if det.get("roi") not in rois:
                errors.append(f"pipeline.json detectors[{idx}] references unknown roi")
            input_size = det.get("input_size", 320)
            if type(input_size) is not int or not (320 <= input_size <= 1024 and input_size % 32 == 0):
                errors.append(f"pipeline.json detectors[{idx}] input_size must be multiple of 32 in [320, 1024]")
            classes = det.get("classes")
            if not isinstance(classes, list) or not 1 <= len(classes) <= 16:
                errors.append(f"pipeline.json detectors[{idx}] classes must have 1..16 entries")

    state_watchers = data.get("state_watchers", [])
    if not isinstance(state_watchers, list) or len(state_watchers) > 16:
        errors.append("pipeline.json state_watchers must be a list of at most 16 items")
    else:
        for idx, watcher in enumerate(state_watchers):
            if not isinstance(watcher, dict):
                errors.append(f"pipeline.json state_watchers[{idx}] must be an object")
                continue
            if watcher.get("roi") not in rois:
                errors.append(f"pipeline.json state_watchers[{idx}] references unknown roi")
            confirm = watcher.get("confirm_frames", 2)
            if type(confirm) is not int or not 1 <= confirm <= 30:
                errors.append(f"pipeline.json state_watchers[{idx}] confirm_frames must be 1..30")
            templates = watcher.get("templates", [])
            if not isinstance(templates, list) or len(templates) > 64:
                errors.append(f"pipeline.json state_watchers[{idx}] templates must be a list <= 64")
            else:
                for t_idx, tpl in enumerate(templates):
                    if not isinstance(tpl, dict):
                        errors.append(f"state_watchers[{idx}].templates[{t_idx}] must be an object")
                        continue
                    luma = tpl.get("luma")
                    chroma = tpl.get("chroma")
                    if luma is not None and (not isinstance(luma, list) or len(luma) != 64):
                        errors.append(f"state_watchers[{idx}].templates[{t_idx}] luma must have 64 ints")
                    if chroma is not None and (not isinstance(chroma, list) or len(chroma) != 32):
                        errors.append(f"state_watchers[{idx}].templates[{t_idx}] chroma must have 32 ints")
                    speech = tpl.get("speech", "")
                    if speech:
                        hits = find_forbidden_wording(speech)
                        if hits:
                            errors.append(
                                f"state_watchers[{idx}].templates[{t_idx}] speech contains forbidden wording: {', '.join(hits)}"
                            )

    ocr_watchers = data.get("ocr_watchers", [])
    if not isinstance(ocr_watchers, list) or len(ocr_watchers) > 8:
        errors.append("pipeline.json ocr_watchers must be a list of at most 8 items")
    else:
        for idx, watcher in enumerate(ocr_watchers):
            if not isinstance(watcher, dict):
                errors.append(f"pipeline.json ocr_watchers[{idx}] must be an object")
                continue
            if watcher.get("roi") not in rois:
                errors.append(f"pipeline.json ocr_watchers[{idx}] references unknown roi")
            interval = watcher.get("min_interval_ms", 1000)
            if type(interval) is not int or interval < MIN_OCR_INTERVAL_MS or interval > 60000:
                errors.append(
                    f"pipeline.json ocr_watchers[{idx}] min_interval_ms must be in [{MIN_OCR_INTERVAL_MS}, 60000]"
                )
            speech_tpl = watcher.get("speech_template", "")
            if speech_tpl:
                hits = find_forbidden_wording(speech_tpl)
                if hits:
                    errors.append(f"ocr_watchers[{idx}] speech_template contains forbidden wording: {', '.join(hits)}")

    if not detectors and not state_watchers and not ocr_watchers:
        errors.append("pipeline.json must configure at least one detector, state_watcher, or ocr_watcher")

    return errors


def compute_manifest(root: Path) -> dict[str, Any]:
    root = root.resolve()
    files: list[dict[str, Any]] = []
    for path in sorted(root.rglob("*")):
        if not path.is_file() or path.name == "manifest.sha256":
            continue
        if path.is_symlink():
            raise ValueError(f"Symlinks are forbidden inside .sfpack: {path.name}")
        rel = path.relative_to(root).as_posix()
        if not is_safe_pack_relpath(rel):
            raise ValueError(f"Unsafe relative path inside .sfpack: {rel}")
        raw = path.read_bytes()
        files.append({
            "path": rel,
            "bytes": len(raw),
            "sha256": hashlib.sha256(raw).hexdigest(),
        })
    return {"schema_version": SFPACK_SCHEMA_VERSION, "files": files}


def _verify_file_map(
    file_bytes: dict[str, bytes],
    *,
    run_lua_stress: bool = False,
) -> ValidationReport:
    from .lua_gate import audit_lua_source, stress_test_lua_native

    errors: list[str] = []
    warnings: list[str] = []

    if len(file_bytes) > MAX_FILES_PER_PACK + 1:
        errors.append(f"pack exceeds max file count ({MAX_FILES_PER_PACK})")

    total_bytes = sum(len(b) for b in file_bytes.values())
    if total_bytes > MAX_PACK_TOTAL_BYTES:
        errors.append(f"pack exceeds max size ({MAX_PACK_TOTAL_BYTES} bytes)")

    for rel in file_bytes:
        if not is_safe_pack_relpath(rel):
            errors.append(f"unsafe file path in pack: {rel}")

    for required in ("pack.json", "pipeline.json", "manifest.sha256"):
        if required not in file_bytes:
            errors.append(f"missing required file: {required}")

    if errors:
        return ValidationReport(ok=False, errors=tuple(errors), total_bytes=total_bytes, file_count=len(file_bytes))

    # Verify manifest.sha256 covers every non-manifest file exactly.
    try:
        manifest = json.loads(file_bytes["manifest.sha256"].decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        return ValidationReport(ok=False, errors=(f"invalid manifest.sha256 JSON: {exc}",), total_bytes=total_bytes, file_count=len(file_bytes))

    if not isinstance(manifest, dict) or manifest.get("schema_version") != SFPACK_SCHEMA_VERSION or not isinstance(manifest.get("files"), list):
        errors.append("manifest.sha256 must have schema_version=1 and files array")
    else:
        listed: dict[str, dict[str, Any]] = {}
        for item in manifest["files"]:
            if not isinstance(item, dict):
                errors.append("manifest.sha256 entry must be an object")
                continue
            rel = item.get("path")
            size = item.get("bytes")
            digest = item.get("sha256")
            if not is_safe_pack_relpath(str(rel)) or rel == "manifest.sha256":
                errors.append(f"manifest.sha256 contains invalid path: {rel!r}")
                continue
            if rel in listed:
                errors.append(f"manifest.sha256 duplicate path: {rel}")
                continue
            if type(size) is not int or size < 0 or not isinstance(digest, str) or not SHA256_RE.fullmatch(digest):
                errors.append(f"manifest.sha256 invalid size/sha256 for {rel}")
                continue
            listed[rel] = item
        actual_non_manifest = {k for k in file_bytes if k != "manifest.sha256"}
        if set(listed.keys()) != actual_non_manifest:
            missing = sorted(set(listed.keys()) - actual_non_manifest)
            extra = sorted(actual_non_manifest - set(listed.keys()))
            if missing:
                errors.append(f"manifest.sha256 lists missing files: {missing}")
            if extra:
                errors.append(f"unlisted files present in pack: {extra}")
        for rel, item in listed.items():
            raw = file_bytes.get(rel)
            if raw is None:
                continue
            if len(raw) != item["bytes"]:
                errors.append(f"byte length mismatch for {rel}: expected {item['bytes']}, got {len(raw)}")
            actual_sha = hashlib.sha256(raw).hexdigest()
            if actual_sha != item["sha256"]:
                errors.append(f"sha256 mismatch for {rel}")

    pack_id: str | None = None
    version: str | None = None
    try:
        pack_meta = json.loads(file_bytes["pack.json"].decode("utf-8"))
        errors.extend(validate_pack_metadata(pack_meta))
        if isinstance(pack_meta, dict):
            pack_id = pack_meta.get("pack_id") if isinstance(pack_meta.get("pack_id"), str) else None
            version = pack_meta.get("version") if isinstance(pack_meta.get("version"), str) else None
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        errors.append(f"invalid pack.json: {exc}")

    try:
        pipeline = json.loads(file_bytes["pipeline.json"].decode("utf-8"))
        errors.extend(validate_pipeline(pipeline))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        errors.append(f"invalid pipeline.json: {exc}")

    if "rules.lua" in file_bytes:
        raw_lua = file_bytes["rules.lua"]
        if len(raw_lua) > MAX_LUA_BYTES:
            errors.append(f"rules.lua exceeds {MAX_LUA_BYTES} bytes")
        elif raw_lua.startswith(b"\x1bLua"):
            errors.append("rules.lua binary Lua bytecode is forbidden")
        else:
            try:
                source = raw_lua.decode("utf-8")
            except UnicodeDecodeError:
                errors.append("rules.lua must be valid UTF-8 text")
            else:
                audit = audit_lua_source(source)
                if not audit.ok:
                    errors.extend(f"rules.lua gate: {e}" for e in audit.errors)
                elif run_lua_stress:
                    stress = stress_test_lua_native(source)
                    if not stress.executed:
                        warnings.append(stress.detail)
                    elif not stress.ok:
                        errors.append(f"rules.lua sandbox stress failed: {stress.detail}")

    return ValidationReport(
        ok=not errors,
        errors=tuple(errors),
        warnings=tuple(warnings),
        pack_id=pack_id,
        version=version,
        total_bytes=total_bytes,
        file_count=len(file_bytes),
    )


def verify_sfpack_directory(directory: Path, *, run_lua_stress: bool = False) -> ValidationReport:
    root = directory.resolve()
    if not root.is_dir():
        return ValidationReport(ok=False, errors=(f"pack directory not found: {directory}",))
    file_bytes: dict[str, bytes] = {}
    for path in sorted(root.rglob("*")):
        if path.is_symlink():
            return ValidationReport(ok=False, errors=(f"symlink forbidden in pack: {path.name}",))
        if not path.is_file():
            continue
        rel = path.relative_to(root).as_posix()
        file_bytes[rel] = path.read_bytes()
    return _verify_file_map(file_bytes, run_lua_stress=run_lua_stress)


def verify_sfpack_archive(zip_path: Path, *, run_lua_stress: bool = False) -> ValidationReport:
    if not zip_path.is_file():
        return ValidationReport(ok=False, errors=(f"archive not found: {zip_path}",))
    file_bytes: dict[str, bytes] = {}
    total = 0
    try:
        with zipfile.ZipFile(zip_path, "r") as zf:
            infos = zf.infolist()
            if len(infos) > MAX_FILES_PER_PACK + 16:
                return ValidationReport(ok=False, errors=("archive has too many entries",))
            for info in infos:
                if info.is_dir():
                    continue
                # Reject zip symlinks (Unix S_IFLNK = 0o120000).
                if (info.external_attr >> 16) & 0o170000 == 0o120000:
                    return ValidationReport(ok=False, errors=(f"symlink entry forbidden: {info.filename}",))
                if not is_safe_pack_relpath(info.filename):
                    return ValidationReport(ok=False, errors=(f"unsafe archive path: {info.filename}",))
                if info.file_size > MAX_PACK_TOTAL_BYTES or total + info.file_size > MAX_PACK_TOTAL_BYTES:
                    return ValidationReport(ok=False, errors=("archive exceeds uncompressed size budget",))
                data = zf.read(info.filename)
                total += len(data)
                if total > MAX_PACK_TOTAL_BYTES:
                    return ValidationReport(ok=False, errors=("archive exceeds uncompressed size budget",))
                file_bytes[info.filename] = data
    except zipfile.BadZipFile as exc:
        return ValidationReport(ok=False, errors=(f"invalid zip archive: {exc}",))
    return _verify_file_map(file_bytes, run_lua_stress=run_lua_stress)
