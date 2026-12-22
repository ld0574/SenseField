"""Native C++17 frame-by-frame replay runner for .sfpack v1 capability packs."""

from __future__ import annotations

import ctypes
import json
import tempfile
import zipfile
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Sequence

from PIL import Image

from .lua_gate import find_native_runtime_library


class _SfRect(ctypes.Structure):
    _fields_ = [("x", ctypes.c_float), ("y", ctypes.c_float), ("w", ctypes.c_float), ("h", ctypes.c_float)]


class _SfRoiDescriptor(ctypes.Structure):
    _fields_ = [
        ("dhash", ctypes.c_uint64),
        ("luma", ctypes.c_uint8 * 64),
        ("chroma", ctypes.c_uint8 * 32),
        ("active_mask", ctypes.c_uint64),
    ]


class _SfStateTemplate(ctypes.Structure):
    _fields_ = [
        ("state_id", ctypes.c_int),
        ("label", ctypes.c_char * 48),
        ("descriptor", _SfRoiDescriptor),
    ]


class _SfStateWatcherConfig(ctypes.Structure):
    _fields_ = [
        ("roi", _SfRect),
        ("max_dhash_distance", ctypes.c_int),
        ("max_luma_mae", ctypes.c_float),
        ("max_chroma_mae", ctypes.c_float),
        ("min_margin", ctypes.c_float),
        ("confirm_frames", ctypes.c_int),
        ("cooldown_ms", ctypes.c_int64),
        ("trigger_mode", ctypes.c_int),
    ]


class _SfStateObservation(ctypes.Structure):
    _fields_ = [
        ("state_id", ctypes.c_int),
        ("prev_state_id", ctypes.c_int),
        ("label", ctypes.c_char * 48),
        ("confidence", ctypes.c_float),
        ("changed", ctypes.c_int),
        ("triggered", ctypes.c_int),
        ("timestamp_ms", ctypes.c_int64),
    ]


class _SfOcrGateConfig(ctypes.Structure):
    _fields_ = [
        ("roi", _SfRect),
        ("min_interval_ms", ctypes.c_int64),
        ("min_dhash_diff", ctypes.c_int),
        ("min_luma_delta", ctypes.c_float),
        ("confirm_frames", ctypes.c_int),
        ("cooldown_ms", ctypes.c_int64),
    ]


class _SfOcrObservation(ctypes.Structure):
    _fields_ = [
        ("text", ctypes.c_char * 128),
        ("confidence", ctypes.c_float),
        ("changed", ctypes.c_int),
        ("triggered", ctypes.c_int),
        ("timestamp_ms", ctypes.c_int64),
    ]


class _SfOcrReadConfig(ctypes.Structure):
    _fields_ = [
        ("roi", _SfRect),
        ("mode", ctypes.c_int),
        ("allow_dash", ctypes.c_int),
        ("allow_symbols", ctypes.c_int),
        ("max_chroma", ctypes.c_int),
        ("min_luma", ctypes.c_int),
        ("min_confidence", ctypes.c_float),
    ]


class _SfOcrReadResult(ctypes.Structure):
    _fields_ = [
        ("text", ctypes.c_char * 128),
        ("confidence", ctypes.c_float),
        ("glyph_count", ctypes.c_int),
    ]


class _SfLuaLimits(ctypes.Structure):
    _fields_ = [
        ("max_memory_bytes", ctypes.c_size_t),
        ("max_instructions", ctypes.c_int),
        ("max_frame_ms", ctypes.c_int),
        ("max_consecutive_faults", ctypes.c_int),
        ("max_intents_per_frame", ctypes.c_int),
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
        ("detections", ctypes.c_void_p),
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


@dataclass(frozen=True)
class ReplayFrameResult:
    frame_index: int
    source: str
    timestamp_ms: int
    states: list[dict[str, Any]] = field(default_factory=list)
    ocr: list[dict[str, Any]] = field(default_factory=list)
    intents: list[dict[str, Any]] = field(default_factory=list)


def _bind_runtime(lib: ctypes.CDLL) -> None:
    lib.sf_state_watcher_create.argtypes = [ctypes.POINTER(_SfStateWatcherConfig), ctypes.POINTER(_SfStateTemplate), ctypes.c_int]
    lib.sf_state_watcher_create.restype = ctypes.c_void_p
    lib.sf_state_watcher_destroy.argtypes = [ctypes.c_void_p]
    lib.sf_state_watcher_step.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int64, ctypes.POINTER(_SfStateObservation)]
    lib.sf_state_watcher_step.restype = ctypes.c_int

    lib.sf_ocr_gate_create.argtypes = [ctypes.POINTER(_SfOcrGateConfig)]
    lib.sf_ocr_gate_create.restype = ctypes.c_void_p
    lib.sf_ocr_gate_destroy.argtypes = [ctypes.c_void_p]
    lib.sf_ocr_gate_should_run.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int64]
    lib.sf_ocr_gate_should_run.restype = ctypes.c_int
    lib.sf_ocr_gate_submit_text.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_float, ctypes.c_int64, ctypes.POINTER(_SfOcrObservation)]
    lib.sf_ocr_gate_submit_text.restype = ctypes.c_int

    lib.sf_ocr_default_read_config.argtypes = [ctypes.POINTER(_SfOcrReadConfig)]
    lib.sf_ocr_read_hud.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.POINTER(_SfOcrReadConfig), ctypes.c_void_p, ctypes.c_int, ctypes.POINTER(_SfOcrReadResult)]
    lib.sf_ocr_read_hud.restype = ctypes.c_int

    lib.sf_lua_default_limits.argtypes = [ctypes.POINTER(_SfLuaLimits)]
    lib.sf_lua_sandbox_create.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(_SfLuaLimits), ctypes.POINTER(ctypes.c_void_p), ctypes.c_char_p, ctypes.c_size_t]
    lib.sf_lua_sandbox_create.restype = ctypes.c_int
    lib.sf_lua_sandbox_step.argtypes = [ctypes.c_void_p, ctypes.POINTER(_SfFrameObservation), ctypes.POINTER(_SfCueIntent), ctypes.c_int, ctypes.POINTER(ctypes.c_int)]
    lib.sf_lua_sandbox_step.restype = ctypes.c_int
    lib.sf_lua_sandbox_destroy.argtypes = [ctypes.c_void_p]


def replay_sfpack_on_images(
    pack_path: Path,
    image_paths: Sequence[Path],
    *,
    frame_interval_ms: int = 1000,
    repeat_each: int = 2,
    lib_path: Path | None = None,
) -> list[ReplayFrameResult]:
    """Execute a real .sfpack through the native C++17 state/OCR/Lua 5.4.7 engine on images."""
    runtime_lib = lib_path or find_native_runtime_library()
    if runtime_lib is None or not runtime_lib.is_file():
        raise FileNotFoundError("libsfpack_runtime not found; build native/ first.")

    lib = ctypes.CDLL(str(runtime_lib))
    _bind_runtime(lib)

    tmp_ctx = None
    pack_dir = Path(pack_path)
    if pack_dir.is_file():
        tmp_ctx = tempfile.TemporaryDirectory(prefix="sfpack-replay-")
        pack_dir = Path(tmp_ctx.name)
        with zipfile.ZipFile(pack_path, "r") as zf:
            zf.extractall(pack_dir)

    state_handles: list[tuple[str, int, dict[int, str]]] = []
    ocr_handles: list[tuple[str, int, _SfOcrReadConfig, dict[str, Any]]] = []
    lua_handle = ctypes.c_void_p()

    try:
        pipeline = json.loads((pack_dir / "pipeline.json").read_text(encoding="utf-8"))
        rois: dict[str, list[float]] = pipeline.get("rois", {})
        rules_file = pack_dir / "rules.lua"

        for idx, sw in enumerate(pipeline.get("state_watchers", [])):
            rect = rois.get(sw.get("roi", ""))
            templates = sw.get("templates", [])
            if not rect or len(rect) != 4 or not templates:
                continue
            cfg = _SfStateWatcherConfig(
                roi=_SfRect(*rect),
                max_dhash_distance=int(sw.get("max_dhash_distance", 12)),
                max_luma_mae=float(sw.get("max_luma_mae", 0.18)),
                max_chroma_mae=float(sw.get("max_chroma_mae", 0.18)),
                min_margin=float(sw.get("min_margin", 0.04)),
                confirm_frames=int(sw.get("confirm_frames", 2)),
                cooldown_ms=int(sw.get("cooldown_ms", 2000)),
                trigger_mode=0 if sw.get("trigger_mode") == "on_change" else (2 if sw.get("trigger_mode") == "while_active" else 1),
            )
            arr_t = (_SfStateTemplate * len(templates))()
            label_map: dict[int, str] = {}
            for t_i, tpl in enumerate(templates):
                sid = int(tpl.get("state_id", t_i + 1))
                lbl = str(tpl.get("label", f"state_{sid}"))
                label_map[sid] = lbl
                arr_t[t_i].state_id = sid
                arr_t[t_i].label = lbl.encode("utf-8")[:47]
                arr_t[t_i].descriptor.dhash = int(str(tpl.get("dhash", "0")), 16)
                arr_t[t_i].descriptor.active_mask = int(str(tpl.get("active_mask", "0")), 16)
                luma = tpl.get("luma", [0] * 64)
                chroma = tpl.get("chroma", [128] * 32)
                for k in range(64):
                    arr_t[t_i].descriptor.luma[k] = int(luma[k]) & 0xFF
                for k in range(32):
                    arr_t[t_i].descriptor.chroma[k] = int(chroma[k]) & 0xFF
            handle = lib.sf_state_watcher_create(ctypes.byref(cfg), arr_t, len(templates))
            if handle:
                state_handles.append((str(sw.get("id", f"state_{idx}")), handle, label_map))

        for idx, ow in enumerate(pipeline.get("ocr_watchers", [])):
            rect = rois.get(ow.get("roi", ""))
            if not rect or len(rect) != 4:
                continue
            gcfg = _SfOcrGateConfig(
                roi=_SfRect(*rect),
                min_interval_ms=max(250, int(ow.get("min_interval_ms", 500))),
                min_dhash_diff=int(ow.get("min_dhash_diff", 3)),
                min_luma_delta=float(ow.get("min_luma_delta", 0.05)),
                confirm_frames=max(1, int(ow.get("confirm_frames", 1))),
                cooldown_ms=int(ow.get("cooldown_ms", 1500)),
            )
            gate = lib.sf_ocr_gate_create(ctypes.byref(gcfg))
            if not gate:
                continue
            rcfg = _SfOcrReadConfig()
            lib.sf_ocr_default_read_config(ctypes.byref(rcfg))
            rcfg.roi = _SfRect(*rect)
            mode_name = str(ow.get("mode", "bright_hud"))
            rcfg.mode = 1 if mode_name == "dark_on_light" else (2 if mode_name == "bright_any" else 0)
            rcfg.allow_dash = 1 if ow.get("allow_dash", True) else 0
            rcfg.allow_symbols = 1 if ow.get("allow_symbols", False) else 0
            if "max_chroma" in ow:
                rcfg.max_chroma = int(ow["max_chroma"])
            if "min_luma" in ow:
                rcfg.min_luma = int(ow["min_luma"])
            ocr_handles.append((str(ow.get("id", f"ocr_{idx}")), gate, rcfg, {"last_text": "", "last_conf": 0.0}))

        if rules_file.is_file():
            raw_lua = rules_file.read_bytes()
            limits = _SfLuaLimits()
            lib.sf_lua_default_limits(ctypes.byref(limits))
            err = ctypes.create_string_buffer(192)
            rc = lib.sf_lua_sandbox_create(raw_lua, len(raw_lua), ctypes.byref(limits), ctypes.byref(lua_handle), err, len(err))
            if rc != 0 or not lua_handle.value:
                raise RuntimeError(f"Lua sandbox load failed ({rc}): {err.value.decode('utf-8', errors='replace')}")

        results: list[ReplayFrameResult] = []
        now_ms = 1000
        frame_idx = 0
        for img_path in image_paths:
            with Image.open(img_path) as im:
                rgba_im = im.convert("RGBA")
                width, height = rgba_im.size
                raw_bytes = rgba_im.tobytes()

            for _ in range(max(1, repeat_each)):
                state_inputs = (_SfStateInput * max(1, len(state_handles)))()
                state_summaries: list[dict[str, Any]] = []
                for s_i, (wid, handle, label_map) in enumerate(state_handles):
                    sobs = _SfStateObservation()
                    lib.sf_state_watcher_step(handle, raw_bytes, width, height, width * 4, now_ms, ctypes.byref(sobs))
                    lbl = label_map.get(sobs.state_id, sobs.label.decode("utf-8", errors="replace"))
                    state_inputs[s_i].watcher_id = wid.encode("utf-8")[:47]
                    state_inputs[s_i].state_id = sobs.state_id
                    state_inputs[s_i].prev_state_id = sobs.prev_state_id
                    state_inputs[s_i].label = lbl.encode("utf-8")[:47]
                    state_inputs[s_i].confidence = sobs.confidence
                    state_inputs[s_i].changed = sobs.changed
                    state_inputs[s_i].triggered = sobs.triggered
                    state_summaries.append({
                        "watcher_id": wid,
                        "state_id": sobs.state_id,
                        "label": lbl,
                        "confidence": round(float(sobs.confidence), 3),
                        "changed": bool(sobs.changed),
                        "triggered": bool(sobs.triggered),
                    })

                ocr_inputs = (_SfOcrInput * max(1, len(ocr_handles)))()
                ocr_summaries: list[dict[str, Any]] = []
                for o_i, (wid, gate, rcfg, memo) in enumerate(ocr_handles):
                    should = lib.sf_ocr_gate_should_run(gate, raw_bytes, width, height, width * 4, now_ms)
                    if should:
                        rres = _SfOcrReadResult()
                        lib.sf_ocr_read_hud(raw_bytes, width, height, width * 4, ctypes.byref(rcfg), None, 0, ctypes.byref(rres))
                        raw_txt = rres.text.decode("utf-8", errors="replace")
                        oobs = _SfOcrObservation()
                        lib.sf_ocr_gate_submit_text(gate, raw_txt.encode("utf-8"), rres.confidence, now_ms, ctypes.byref(oobs))
                        txt = oobs.text.decode("utf-8", errors="replace")
                        conf = float(oobs.confidence)
                        changed = bool(oobs.changed)
                        triggered = bool(oobs.triggered)
                        memo["last_text"] = txt
                        memo["last_conf"] = conf
                    else:
                        txt = memo["last_text"]
                        conf = memo["last_conf"]
                        changed = False
                        triggered = False
                    ocr_inputs[o_i].watcher_id = wid.encode("utf-8")[:47]
                    ocr_inputs[o_i].text = txt.encode("utf-8")[:127]
                    ocr_inputs[o_i].confidence = conf
                    ocr_inputs[o_i].changed = 1 if changed else 0
                    ocr_inputs[o_i].triggered = 1 if triggered else 0
                    ocr_summaries.append({
                        "watcher_id": wid,
                        "ran": bool(should),
                        "text": txt,
                        "confidence": round(conf, 3),
                        "changed": changed,
                        "triggered": triggered,
                    })

                emitted: list[dict[str, Any]] = []
                if lua_handle.value:
                    fobs = _SfFrameObservation(
                        timestamp_ms=now_ms,
                        screen_width=width,
                        screen_height=height,
                        detections=None,
                        detection_count=0,
                        states=state_inputs if state_handles else None,
                        state_count=len(state_handles),
                        ocr=ocr_inputs if ocr_handles else None,
                        ocr_count=len(ocr_handles),
                    )
                    intents = (_SfCueIntent * 8)()
                    count = ctypes.c_int(0)
                    rc = lib.sf_lua_sandbox_step(lua_handle, ctypes.byref(fobs), intents, 8, ctypes.byref(count))
                    if rc != 0:
                        raise RuntimeError(f"Lua sandbox step error ({rc}) on frame {frame_idx}")
                    for k in range(count.value):
                        it = intents[k]
                        item: dict[str, Any] = {
                            "kind": it.kind.decode("utf-8", errors="replace"),
                            "text": it.text.decode("utf-8", errors="replace"),
                            "direction": it.direction,
                            "tone": it.tone,
                            "haptic": it.haptic,
                            "priority": it.priority,
                        }
                        if it.has_highlight:
                            item["highlight"] = {
                                "x": round(float(it.highlight_rect.x), 3),
                                "y": round(float(it.highlight_rect.y), 3),
                                "w": round(float(it.highlight_rect.w), 3),
                                "h": round(float(it.highlight_rect.h), 3),
                                "label": it.highlight_label.decode("utf-8", errors="replace"),
                            }
                        emitted.append(item)

                results.append(ReplayFrameResult(
                    frame_index=frame_idx,
                    source=Path(img_path).name,
                    timestamp_ms=now_ms,
                    states=state_summaries,
                    ocr=ocr_summaries,
                    intents=emitted,
                ))
                now_ms += frame_interval_ms
                frame_idx += 1
        return results
    finally:
        if lua_handle.value:
            lib.sf_lua_sandbox_destroy(lua_handle)
        for _, handle, _ in state_handles:
            lib.sf_state_watcher_destroy(handle)
        for _, gate, _, _ in ocr_handles:
            lib.sf_ocr_gate_destroy(gate)
        if tmp_ctx is not None:
            tmp_ctx.cleanup()
