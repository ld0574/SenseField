"""CLI entrypoint for validating, building, auditing, and exporting .sfpack v1 capability packs."""

from __future__ import annotations

import argparse
import json
from pathlib import Path

from . import (
    STARTER_TEMPLATES,
    audit_lua_source,
    build_sfpack_zip,
    build_starter_pack,
    export_yolox_training_recipe,
    replay_sfpack_on_images,
    stress_test_lua_native,
    verify_sfpack_archive,
    verify_sfpack_directory,
)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_val = sub.add_parser("validate", help="Validate a .sfpack directory or archive")
    p_val.add_argument("target", type=Path)
    p_val.add_argument("--stress-lua", action="store_true", help="Run native Lua 5.4.7 sandbox replay")

    p_lua = sub.add_parser("audit-lua", help="Run static + native sandbox audit on a rules.lua file")
    p_lua.add_argument("script", type=Path)

    p_tpl = sub.add_parser("build-starters", help="Build starter declarative .sfpack archives")
    p_tpl.add_argument("--output-dir", type=Path, default=Path("output/sfpacks"))

    p_pack = sub.add_parser("pack", help="Pack a validated directory into a .sfpack zip archive")
    p_pack.add_argument("source_dir", type=Path)
    p_pack.add_argument("zip_path", type=Path)

    p_rec = sub.add_parser("export-recipe", help="Export YOLOX training recipe + free-GPU notebook")
    p_rec.add_argument("--pack-id", required=True)
    p_rec.add_argument("--game-name", required=True)
    p_rec.add_argument("--classes", required=True, help="Comma-separated class names")
    p_rec.add_argument("--roi", default="0.02,0.0,0.20,0.38", help="Normalized x,y,w,h")
    p_rec.add_argument("--output-dir", type=Path, required=True)

    p_rep = sub.add_parser("replay", help="Replay a .sfpack through the native C++17 runtime on images")
    p_rep.add_argument("pack", type=Path)
    p_rep.add_argument("images", type=Path, nargs="+")
    p_rep.add_argument("--repeat", type=int, default=2, help="Frames per image (for confirm_frames)")
    p_rep.add_argument("--interval-ms", type=int, default=1000)

    args = parser.parse_args(argv)

    if args.command == "validate":
        target: Path = args.target
        report = (
            verify_sfpack_directory(target, run_lua_stress=args.stress_lua)
            if target.is_dir()
            else verify_sfpack_archive(target, run_lua_stress=args.stress_lua)
        )
        print(json.dumps({
            "ok": report.ok,
            "pack_id": report.pack_id,
            "version": report.version,
            "files": report.file_count,
            "bytes": report.total_bytes,
            "errors": list(report.errors),
            "warnings": list(report.warnings),
        }, ensure_ascii=False, indent=2))
        return 0 if report.ok else 1

    if args.command == "audit-lua":
        source = args.script.read_text(encoding="utf-8")
        static = audit_lua_source(source)
        stress = stress_test_lua_native(source) if static.ok else None
        payload = {
            "static_ok": static.ok,
            "static_errors": list(static.errors),
            "stress": None if stress is None else {
                "ok": stress.ok,
                "executed": stress.executed,
                "detail": stress.detail,
                "elapsed_us": stress.elapsed_us,
                "peak_memory_bytes": stress.peak_memory_bytes,
                "emitted_count": stress.emitted_count,
            },
        }
        print(json.dumps(payload, ensure_ascii=False, indent=2))
        return 0 if (static.ok and (stress is None or stress.ok)) else 1

    if args.command == "build-starters":
        all_ok = True
        for pack_id in STARTER_TEMPLATES:
            pack_dir = args.output_dir / pack_id / STARTER_TEMPLATES[pack_id]["pack"]["version"]
            zip_out = args.output_dir / f"{pack_id}-{STARTER_TEMPLATES[pack_id]['pack']['version']}.sfpack"
            report = build_starter_pack(pack_id, pack_dir, zip_path=zip_out, run_lua_stress=True)
            print(f"{pack_id}: ok={report.ok} bytes={report.total_bytes} warnings={list(report.warnings)} errors={list(report.errors)}")
            if not report.ok:
                all_ok = False
        return 0 if all_ok else 1

    if args.command == "pack":
        report = build_sfpack_zip(args.source_dir, args.zip_path, run_lua_stress=True)
        print(json.dumps({"ok": report.ok, "errors": list(report.errors), "warnings": list(report.warnings)}, ensure_ascii=False))
        return 0 if report.ok else 1

    if args.command == "export-recipe":
        roi = [float(x.strip()) for x in args.roi.split(",")]
        classes = [c.strip() for c in args.classes.split(",") if c.strip()]
        r_path, nb_path = export_yolox_training_recipe(
            pack_id=args.pack_id, game_name=args.game_name, classes=classes, roi=roi, output_dir=args.output_dir
        )
        print(json.dumps({"recipe": str(r_path), "notebook": str(nb_path)}, ensure_ascii=False))
        return 0

    if args.command == "replay":
        frames = replay_sfpack_on_images(
            args.pack,
            args.images,
            frame_interval_ms=args.interval_ms,
            repeat_each=args.repeat,
        )
        print(json.dumps([
            {
                "frame": f.frame_index,
                "source": f.source,
                "timestamp_ms": f.timestamp_ms,
                "states": f.states,
                "ocr": f.ocr,
                "intents": f.intents,
            }
            for f in frames
        ], ensure_ascii=False, indent=2))
        return 0

    return 2


if __name__ == "__main__":
    raise SystemExit(main())
