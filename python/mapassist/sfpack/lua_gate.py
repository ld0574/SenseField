"""Static security gate + real native C++ Lua 5.4.7 sandbox stress test."""

from __future__ import annotations

import ctypes
import os
import re
from dataclasses import dataclass
from pathlib import Path

from .schema import MAX_LUA_BYTES, find_forbidden_wording

FORBIDDEN_LUA_IDENTIFIERS: frozenset[str] = frozenset({
    "io",
    "os",
    "package",
    "debug",
    "coroutine",
    "require",
    "dofile",
    "loadfile",
    "load",
    "loadstring",
    "getmetatable",
    "setmetatable",
    "rawget",
    "rawset",
    "rawequal",
    "rawlen",
    "collectgarbage",
    "_G",
    "_ENV",
    "setfenv",
    "getfenv",
    "ffi",
})

_FORBIDDEN_ATTR_PATTERNS: tuple[tuple[str, re.Pattern[str]], ...] = (
    ("string.dump", re.compile(r"\bstring\s*\.\s*dump\b")),
)


@dataclass(frozen=True)
class LuaAuditResult:
    ok: bool
    errors: tuple[str, ...]


@dataclass(frozen=True)
class LuaStressResult:
    ok: bool
    executed: bool
    detail: str
    elapsed_us: int = 0
    peak_memory_bytes: int = 0
    emitted_count: int = 0


def _strip_comments_and_extract_strings(source: str) -> tuple[str, list[str]]:
    """Strip Lua comments and return (code_without_strings_or_comments, string_literals)."""
    code_out: list[str] = []
    strings: list[str] = []
    i = 0
    n = len(source)
    while i < n:
        ch = source[i]
        # Line or block comment: -- or --[[ ... ]]
        if ch == "-" and i + 1 < n and source[i + 1] == "-":
            i += 2
            if i < n and source[i] == "[":
                eq = 0
                j = i + 1
                while j < n and source[j] == "=":
                    eq += 1
                    j += 1
                if j < n and source[j] == "[":
                    closer = "]" + ("=" * eq) + "]"
                    end = source.find(closer, j + 1)
                    i = n if end < 0 else end + len(closer)
                    code_out.append(" ")
                    continue
            nl = source.find("\n", i)
            i = n if nl < 0 else nl + 1
            code_out.append("\n")
            continue
        # Quoted strings
        if ch in {"'", '"'}:
            quote = ch
            i += 1
            buf: list[str] = []
            while i < n:
                c = source[i]
                if c == "\\" and i + 1 < n:
                    buf.append(source[i + 1])
                    i += 2
                    continue
                if c == quote:
                    i += 1
                    break
                buf.append(c)
                i += 1
            strings.append("".join(buf))
            code_out.append(" ")
            continue
        # Long bracket strings [[ ... ]]
        if ch == "[":
            eq = 0
            j = i + 1
            while j < n and source[j] == "=":
                eq += 1
                j += 1
            if j < n and source[j] == "[":
                closer = "]" + ("=" * eq) + "]"
                end = source.find(closer, j + 1)
                if end < 0:
                    strings.append(source[j + 1:])
                    i = n
                else:
                    strings.append(source[j + 1:end])
                    i = end + len(closer)
                code_out.append(" ")
                continue
        code_out.append(ch)
        i += 1
    return "".join(code_out), strings


def audit_lua_source(source: str) -> LuaAuditResult:
    errors: list[str] = []
    if not isinstance(source, str) or not source.strip():
        return LuaAuditResult(ok=False, errors=("rules.lua must be non-empty UTF-8 text",))
    raw = source.encode("utf-8")
    if len(raw) > MAX_LUA_BYTES:
        errors.append(f"rules.lua exceeds {MAX_LUA_BYTES} bytes")
    if raw.startswith(b"\x1bLua") or "\x00" in source:
        errors.append("rules.lua contains forbidden binary bytecode or NUL byte")

    code_only, string_literals = _strip_comments_and_extract_strings(source)

    if not re.search(r"\bfunction\s+on_frame\s*\(", code_only):
        errors.append("rules.lua must define function on_frame(obs, state)")

    # Check bare identifiers not preceded by '.' or ':' so table fields like obs.os are not misread,
    # except explicit forbidden globals or explicit string.dump.
    for match in re.finditer(r"(?<![.:A-Za-z0-9_])([A-Za-z_][A-Za-z0-9_]*)\b", code_only):
        ident = match.group(1)
        if ident in FORBIDDEN_LUA_IDENTIFIERS:
            errors.append(f"forbidden Lua identifier: {ident}")

    for label, pattern in _FORBIDDEN_ATTR_PATTERNS:
        if pattern.search(code_only):
            errors.append(f"forbidden Lua call: {label}")

    for literal in string_literals:
        hits = find_forbidden_wording(literal)
        if hits:
            errors.append(f"rules.lua string literal contains forbidden execution wording: {', '.join(hits)}")

    # Deduplicate while preserving order.
    deduped = tuple(dict.fromkeys(errors))
    return LuaAuditResult(ok=not deduped, errors=deduped)


# --- Native C++ Lua 5.4.7 ctypes bridge ---

class _SfRect(ctypes.Structure):
    _fields_ = [("x", ctypes.c_float), ("y", ctypes.c_float), ("w", ctypes.c_float), ("h", ctypes.c_float)]


class _SfLuaLimits(ctypes.Structure):
    _fields_ = [
        ("max_memory_bytes", ctypes.c_size_t),
        ("max_instructions", ctypes.c_int),
        ("max_frame_ms", ctypes.c_int),
        ("max_consecutive_faults", ctypes.c_int),
        ("max_intents_per_frame", ctypes.c_int),
    ]


class _SfDetectionInput(ctypes.Structure):
    _fields_ = [
        ("label", ctypes.c_char * 48),
        ("class_id", ctypes.c_int),
        ("confidence", ctypes.c_float),
        ("bbox", _SfRect),
        ("sector", ctypes.c_int),
        ("pan", ctypes.c_float),
        ("distance", ctypes.c_float),
    ]


class _SfStateInput(ctypes.Structure):
    _fields_ = [
        ("watcher_id", ctypes.c_char * 48),
        ("state_id", ctypes.c_int),
        ("prev_state_id", ctypes.c_int),
        ("label", ctypes.c_char * 48),
        ("confidence", ctypes.c_float),
        ("changed", ctypes.c_int),
        ("triggered", ctypes.c_int),
    ]


class _SfOcrInput(ctypes.Structure):
    _fields_ = [
        ("watcher_id", ctypes.c_char * 48),
        ("text", ctypes.c_char * 128),
        ("confidence", ctypes.c_float),
        ("changed", ctypes.c_int),
        ("triggered", ctypes.c_int),
    ]


class _SfFrameObservation(ctypes.Structure):
    _fields_ = [
        ("timestamp_ms", ctypes.c_int64),
        ("screen_width", ctypes.c_int),
        ("screen_height", ctypes.c_int),
        ("detections", ctypes.POINTER(_SfDetectionInput)),
        ("detection_count", ctypes.c_int),
        ("states", ctypes.POINTER(_SfStateInput)),
        ("state_count", ctypes.c_int),
        ("ocr", ctypes.POINTER(_SfOcrInput)),
        ("ocr_count", ctypes.c_int),
    ]


class _SfCueIntent(ctypes.Structure):
    _fields_ = [
        ("kind", ctypes.c_char * 32),
        ("text", ctypes.c_char * 96),
        ("direction", ctypes.c_int),
        ("pan", ctypes.c_float),
        ("haptic", ctypes.c_int),
        ("tone", ctypes.c_int),
        ("priority", ctypes.c_int),
        ("cooldown_ms", ctypes.c_int),
        ("ttl_ms", ctypes.c_int),
        ("has_highlight", ctypes.c_int),
        ("highlight_rect", _SfRect),
        ("highlight_label", ctypes.c_char * 48),
    ]


class _SfLuaStats(ctypes.Structure):
    _fields_ = [
        ("last_elapsed_us", ctypes.c_int64),
        ("memory_bytes", ctypes.c_size_t),
        ("peak_memory_bytes", ctypes.c_size_t),
        ("consecutive_faults", ctypes.c_int),
        ("tripped", ctypes.c_int),
        ("last_error", ctypes.c_char * 192),
    ]


def find_native_runtime_library() -> Path | None:
    env_path = os.environ.get("SF_PACK_RUNTIME_LIB", "").strip()
    if env_path:
        p = Path(env_path)
        if p.is_file():
            return p
    repo_root = Path(__file__).resolve().parents[3]
    names = ("libsfpack_runtime.dylib", "libsfpack_runtime.so")
    for build_dir in ("build/native", "build/native-goal-check", "build/native-release"):
        for name in names:
            candidate = repo_root / build_dir / name
            if candidate.is_file():
                return candidate
    return None


def stress_test_lua_native(source: str, library_path: Path | None = None) -> LuaStressResult:
    lib_path = library_path or find_native_runtime_library()
    if lib_path is None or not lib_path.is_file():
        return LuaStressResult(
            ok=True,
            executed=False,
            detail="native libsfpack_runtime not built; skipped dynamic sandbox replay",
        )

    lib = ctypes.CDLL(str(lib_path))
    lib.sf_lua_default_limits.argtypes = [ctypes.POINTER(_SfLuaLimits)]
    lib.sf_lua_sandbox_create.argtypes = [
        ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(_SfLuaLimits),
        ctypes.POINTER(ctypes.c_void_p), ctypes.c_char_p, ctypes.c_size_t,
    ]
    lib.sf_lua_sandbox_create.restype = ctypes.c_int
    lib.sf_lua_sandbox_step.argtypes = [
        ctypes.c_void_p, ctypes.POINTER(_SfFrameObservation),
        ctypes.POINTER(_SfCueIntent), ctypes.c_int, ctypes.POINTER(ctypes.c_int),
    ]
    lib.sf_lua_sandbox_step.restype = ctypes.c_int
    lib.sf_lua_sandbox_read_stats.argtypes = [ctypes.c_void_p, ctypes.POINTER(_SfLuaStats)]
    lib.sf_lua_sandbox_destroy.argtypes = [ctypes.c_void_p]

    limits = _SfLuaLimits()
    lib.sf_lua_default_limits(ctypes.byref(limits))
    raw = source.encode("utf-8")
    handle = ctypes.c_void_p()
    err_buf = ctypes.create_string_buffer(192)
    rc = lib.sf_lua_sandbox_create(raw, len(raw), ctypes.byref(limits), ctypes.byref(handle), err_buf, 192)
    if rc != 0 or not handle.value:
        return LuaStressResult(
            ok=False,
            executed=True,
            detail=f"sandbox create failed (rc={rc}): {err_buf.value.decode('utf-8', 'replace')}",
        )

    try:
        intents = (_SfCueIntent * 8)()
        count = ctypes.c_int(0)
        stats = _SfLuaStats()
        total_emitted = 0
        max_us = 0

        # Synthetic probe frames: empty, detection, state trigger, OCR trigger.
        det = _SfDetectionInput(
            label=b"enemy", class_id=2, confidence=0.88,
            bbox=_SfRect(0.1, 0.1, 0.05, 0.05), sector=5, pan=-1.0, distance=0.22,
        )
        st = _SfStateInput(
            watcher_id=b"turn_badge", state_id=1, prev_state_id=0,
            label=b"my_turn", confidence=0.95, changed=1, triggered=1,
        )
        ocr = _SfOcrInput(
            watcher_id=b"timer", text="4".encode("utf-8"), confidence=0.93, changed=1, triggered=1,
        )
        scenarios = [
            _SfFrameObservation(1000, 1920, 1080, None, 0, None, 0, None, 0),
            _SfFrameObservation(1500, 1920, 1080, ctypes.pointer(det), 1, None, 0, None, 0),
            _SfFrameObservation(2000, 1920, 1080, None, 0, ctypes.pointer(st), 1, None, 0),
            _SfFrameObservation(2500, 1920, 1080, None, 0, None, 0, ctypes.pointer(ocr), 1),
        ]
        for idx, frame in enumerate(scenarios):
            step_rc = lib.sf_lua_sandbox_step(handle, ctypes.byref(frame), intents, 8, ctypes.byref(count))
            lib.sf_lua_sandbox_read_stats(handle, ctypes.byref(stats))
            max_us = max(max_us, int(stats.last_elapsed_us))
            if step_rc != 0 or stats.tripped:
                return LuaStressResult(
                    ok=False,
                    executed=True,
                    detail=f"scenario {idx} failed (rc={step_rc}): {stats.last_error.decode('utf-8', 'replace')}",
                    elapsed_us=max_us,
                    peak_memory_bytes=int(stats.peak_memory_bytes),
                )
            for i in range(count.value):
                text = intents[i].text.decode("utf-8", "replace")
                hits = find_forbidden_wording(text)
                if hits:
                    return LuaStressResult(
                        ok=False,
                        executed=True,
                        detail=f"emitted cue text contains forbidden wording: {', '.join(hits)}",
                        elapsed_us=max_us,
                        peak_memory_bytes=int(stats.peak_memory_bytes),
                    )
            total_emitted += int(count.value)
        return LuaStressResult(
            ok=True,
            executed=True,
            detail="sandbox stress passed",
            elapsed_us=max_us,
            peak_memory_bytes=int(stats.peak_memory_bytes),
            emitted_count=total_emitted,
        )
    finally:
        lib.sf_lua_sandbox_destroy(handle)
