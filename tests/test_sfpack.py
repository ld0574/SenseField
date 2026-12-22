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
