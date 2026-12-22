from __future__ import annotations

import ctypes
import json
import zipfile
from pathlib import Path

from mapassist.sfpack import (
    STARTER_TEMPLATES,
    audit_lua_source,
    build_sfpack_directory,
    build_sfpack_zip,
    build_starter_pack,
    export_yolox_training_recipe,
    extract_roi_descriptor_rgba,
    find_native_runtime_library,
    stress_test_lua_native,
    verify_sfpack_archive,
)


def test_starter_packs_build_validate_and_pass_native_lua_sandbox(tmp_path: Path) -> None:
    lib = find_native_runtime_library()
    assert lib is not None and lib.is_file(), "native libsfpack_runtime must be built for stress tests"
    for pack_id in STARTER_TEMPLATES:
        pack_dir = tmp_path / pack_id
        zip_path = tmp_path / f"{pack_id}.sfpack"
        report = build_starter_pack(pack_id, pack_dir, zip_path=zip_path, run_lua_stress=True)
        assert report.ok, f"{pack_id} failed: {report.errors}"
        assert report.pack_id == pack_id
        assert not report.warnings
        assert zip_path.is_file()


def test_lua_static_and_native_gates_reject_escapes_loops_and_cheat_wording() -> None:
    bad_io = 'function on_frame(obs, state) io.open("/etc/passwd") return {} end'
    assert not audit_lua_source(bad_io).ok

    bad_os = 'function on_frame(obs, state) os.execute("id") return {} end'
    assert not audit_lua_source(bad_os).ok

    bad_dump = 'function on_frame(obs, state) return string.dump(on_frame) end'
    assert not audit_lua_source(bad_dump).ok

    cheat_phrase = "自" + "动" + "点" + "击"
    bad_wording = f'function on_frame(obs, state) return {{{{ kind="state", text="{cheat_phrase}" }}}} end'
    audit = audit_lua_source(bad_wording)
    assert not audit.ok
    assert any("forbidden execution wording" in e for e in audit.errors)

    # Infinite loop passes static syntax but is caught by native Lua 5.4.7 circuit breaker.
    loop_script = "function on_frame(obs, state) while true do end end"
    assert audit_lua_source(loop_script).ok
    stress = stress_test_lua_native(loop_script)
    assert stress.executed and not stress.ok


def test_descriptor_python_matches_native_cpp_bit_for_bit() -> None:
    lib_path = find_native_runtime_library()
    assert lib_path is not None

    class SfRect(ctypes.Structure):
        _fields_ = [("x", ctypes.c_float), ("y", ctypes.c_float), ("w", ctypes.c_float), ("h", ctypes.c_float)]

    class SfDesc(ctypes.Structure):
        _fields_ = [
            ("dhash", ctypes.c_uint64),
            ("luma", ctypes.c_uint8 * 64),
            ("chroma", ctypes.c_uint8 * 32),
            ("active_mask", ctypes.c_uint64),
        ]

    lib = ctypes.CDLL(str(lib_path))
    lib.sf_extract_roi_descriptor.argtypes = [
        ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, SfRect, ctypes.POINTER(SfDesc)
    ]
    lib.sf_extract_roi_descriptor.restype = ctypes.c_int

    w, h = 96, 64
    rgba = bytearray(w * h * 4)
    for y in range(h):
        for x in range(w):
            idx = (y * w + x) * 4
            rgba[idx] = (x * 7 + y * 3) & 255
            rgba[idx + 1] = (x * 3 + y * 11) & 255
            rgba[idx + 2] = (x * 13 + y * 5) & 255
            rgba[idx + 3] = 255

    roi = (0.12, 0.18, 0.55, 0.48)
    py_desc = extract_roi_descriptor_rgba(bytes(rgba), w, h, w * 4, roi)

    c_desc = SfDesc()
    rc = lib.sf_extract_roi_descriptor(bytes(rgba), w, h, w * 4, SfRect(*roi), ctypes.byref(c_desc))
    assert rc == 1
    assert f"{c_desc.dhash:016x}" == py_desc["dhash"]
    assert list(c_desc.luma) == py_desc["luma"]
    assert list(c_desc.chroma) == py_desc["chroma"]


def test_sfpack_archive_rejects_tampering_and_path_traversal(tmp_path: Path) -> None:
    pack_dir = tmp_path / "good"
    zip_path = tmp_path / "good.sfpack"
    report = build_starter_pack("doudizhu-turn-ocr", pack_dir, zip_path=zip_path, run_lua_stress=True)
    assert report.ok

    # Tamper with rules.lua inside the archive without updating manifest.sha256.
    tampered = tmp_path / "tampered.sfpack"
    with zipfile.ZipFile(zip_path, "r") as src, zipfile.ZipFile(tampered, "w") as dst:
        for info in src.infolist():
            data = src.read(info.filename)
            if info.filename == "rules.lua":
                data += b"\n-- tampered\n"
            dst.writestr(info.filename, data)
    bad_report = verify_sfpack_archive(tampered)
    assert not bad_report.ok
    assert any("sha256 mismatch" in e or "byte length mismatch" in e for e in bad_report.errors)

    # Path traversal archive rejected.
    traversal = tmp_path / "traversal.sfpack"
    with zipfile.ZipFile(traversal, "w") as zf:
        zf.writestr("../escape.txt", "nope")
    trav_report = verify_sfpack_archive(traversal)
    assert not trav_report.ok
    assert any("unsafe archive path" in e for e in trav_report.errors)


def test_export_yolox_recipe_generates_valid_notebook(tmp_path: Path) -> None:
    recipe_path, nb_path = export_yolox_training_recipe(
        pack_id="lolm-minimap-radar",
        game_name="英雄联盟手游",
        classes=["enemy", "player"],
        roi=[0.015, 0.015, 0.185, 0.36],
        output_dir=tmp_path,
    )
    recipe = json.loads(recipe_path.read_text(encoding="utf-8"))
    nb = json.loads(nb_path.read_text(encoding="utf-8"))
    assert recipe["detector_family"] == "yolox-nano-ncnn"
    assert nb["nbformat"] == 4 and len(nb["cells"]) >= 3


def test_ocr_min_interval_and_forbidden_permission_rejected(tmp_path: Path) -> None:
    spec = json.loads(json.dumps(STARTER_TEMPLATES["doudizhu-turn-ocr"]))
    spec["pack"]["permissions"].append("inject_input")
    spec["pipeline"]["ocr_watchers"][0]["min_interval_ms"] = 50
    report = build_sfpack_directory(tmp_path / "bad_perm", spec["pack"], spec["pipeline"])
    assert not report.ok
    assert any("forbidden or unknown permission" in e for e in report.errors)
    assert any("min_interval_ms" in e for e in report.errors)


def test_native_replay_runs_state_watcher_hud_ocr_and_lua_end_to_end(tmp_path: Path) -> None:
    from PIL import Image, ImageDraw
    from mapassist.sfpack import extract_roi_descriptor_rgba, replay_sfpack_on_images

    # Render two clean 320x180 HUD frames:
    # Frame A: dark idle screen (no button, no digits)
    # Frame B: amber button on left + crisp white "18" timer on top-right
    idle = Image.new("RGBA", (320, 180), (18, 30, 34, 255))
    idle_path = tmp_path / "idle.png"
    idle.save(idle_path)

    active = Image.new("RGBA", (320, 180), (18, 30, 34, 255))
    draw = ImageDraw.Draw(active)
    # Distinct button anchor at [0.10, 0.60, 0.30, 0.25]
    draw.rectangle((32, 108, 128, 153), fill=(215, 165, 55, 255), outline=(255, 235, 160, 255), width=3)
    draw.rectangle((48, 120, 112, 141), fill=(24, 38, 42, 255))
    # Crisp white "18" in timer ROI [0.55, 0.05, 0.35, 0.35] (x=176..288, y=9..72)
    # Plus a vivid golden coin icon on the left of "18" that chroma filtering must ignore.
    draw.rectangle((184, 22, 206, 48), fill=(242, 195, 40, 255))
    # Digit '1'
    draw.rectangle((220, 18, 226, 56), fill=(248, 245, 230, 255))
    draw.rectangle((216, 22, 221, 26), fill=(248, 245, 230, 255))
    draw.rectangle((216, 52, 230, 56), fill=(248, 245, 230, 255))
    # Digit '8' with two clear interior holes
    draw.rectangle((242, 18, 266, 56), fill=(248, 245, 230, 255))
    draw.rectangle((248, 24, 260, 33), fill=(18, 30, 34, 255))
    draw.rectangle((248, 39, 260, 50), fill=(18, 30, 34, 255))
    active_path = tmp_path / "active.png"
    active.save(active_path)

    desc = extract_roi_descriptor_rgba(active.tobytes(), 320, 180, 320 * 4, (0.10, 0.60, 0.30, 0.25))
    pack = {
        "schema_version": 1,
        "pack_id": "replay-e2e-test",
        "version": "1.0.0",
        "name": "端到端回放验证",
        "game_name": "测试游戏",
        "target_packages": ["com.example.replay"],
        "orientation": "landscape",
        "summary": "验证状态模板、内置 HUD OCR 门控与 Lua 沙盒联动。",
        "author": "测试",
        "trust_tier": "local_self_test",
        "min_engine_version": 1,
        "primitives": ["roi_state", "roi_ocr"],
        "permissions": ["media_projection", "overlay"],
        "sample_cues": [{"text": "进入准备", "direction": 0, "haptic": 1, "tone": 1}],
    }
    pipeline = {
        "schema_version": 1,
        "rois": {
            "btn": [0.10, 0.60, 0.30, 0.25],
            "timer": [0.55, 0.05, 0.35, 0.35],
        },
        "detectors": [],
        "state_watchers": [
            {
                "id": "btn",
                "roi": "btn",
                "confirm_frames": 2,
                "cooldown_ms": 2000,
                "trigger_mode": "on_enter",
                "templates": [{"state_id": 1, "label": "ready", **desc}],
            }
        ],
        "ocr_watchers": [
            {
                "id": "timer",
                "roi": "timer",
                "mode": "bright_hud",
                "allow_dash": False,
                "min_interval_ms": 500,
                "confirm_frames": 2,
                "cooldown_ms": 1500,
            }
        ],
    }
    rules = """
function on_frame(obs, state)
    local out = {}
    for _, s in ipairs(obs.states) do
        if s.watcher_id == "btn" and s.triggered and s.label == "ready" then
            out[#out + 1] = { kind = "state", text = "准备就绪", tone = 1, haptic = 1, priority = 70,
                highlight = { x = 0.1, y = 0.6, w = 0.3, h = 0.25, label = "操作区" } }
        end
    end
    for _, o in ipairs(obs.ocr) do
        if o.watcher_id == "timer" and o.triggered then
            out[#out + 1] = { kind = "ocr", text = "倒计时" .. o.text .. "秒", tone = 2, haptic = 2, priority = 85 }
        end
    end
    return out
end
"""
    pack_zip = tmp_path / "replay-e2e.sfpack"
    rep = build_sfpack_directory(tmp_path / "pack_src", pack, pipeline, rules_lua=rules, run_lua_stress=True)
    assert rep.ok, rep.errors
    rep_zip = build_sfpack_zip(tmp_path / "pack_src", pack_zip, run_lua_stress=True)
    assert rep_zip.ok, rep_zip.errors

    frames = replay_sfpack_on_images(pack_zip, [idle_path, active_path], frame_interval_ms=800, repeat_each=2)
    assert len(frames) == 4
    assert frames[0].intents == [] and frames[1].intents == []
    # Frame 3 (second repeat of active) must confirm BOTH state watcher AND 2-frame OCR gate!
    texts = [it["text"] for it in frames[3].intents]
    assert "准备就绪" in texts
    assert "倒计时18秒" in texts
    state_intent = [it for it in frames[3].intents if it["kind"] == "state"][0]
    assert state_intent["highlight"]["label"] == "操作区"
