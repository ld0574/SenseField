"""Build .sfpack v1 directories/archives, compute descriptors, and export YOLOX recipes."""

from __future__ import annotations

import json
import math
import zipfile
from pathlib import Path
from typing import Any

from .schema import (
    SFPACK_SCHEMA_VERSION,
    ValidationReport,
    compute_manifest,
    is_safe_pack_relpath,
    verify_sfpack_archive,
    verify_sfpack_directory,
)


def _clamp_int(val: int, lo: int, hi: int) -> int:
    return lo if val < lo else (hi if val > hi else val)


def _pixel_luma(r: int, g: int, b: int) -> int:
    return (77 * r + 150 * g + 29 * b) >> 8


def _sample_rgba(
    rgba: bytes, width: int, height: int, row_stride: int,
    roi: tuple[float, float, float, float], gx: int, gy: int, grid_w: int, grid_h: int,
) -> tuple[int, int, int]:
    rx, ry, rw, rh = roi
    x0 = _clamp_int(int(math.floor(rx * width)), 0, width - 1)
    y0 = _clamp_int(int(math.floor(ry * height)), 0, height - 1)
    x1 = _clamp_int(int(math.ceil((rx + rw) * width)), x0 + 1, width)
    y1 = _clamp_int(int(math.ceil((ry + rh) * height)), y0 + 1, height)
    x = _clamp_int(x0 + (2 * gx + 1) * (x1 - x0) // (2 * grid_w), x0, x1 - 1)
    y = _clamp_int(y0 + (2 * gy + 1) * (y1 - y0) // (2 * grid_h), y0, y1 - 1)
    idx = y * row_stride + x * 4
    return rgba[idx], rgba[idx + 1], rgba[idx + 2]


def extract_roi_descriptor_rgba(
    rgba: bytes, width: int, height: int, row_stride: int,
    roi: tuple[float, float, float, float],
) -> dict[str, Any]:
    """Exact Python counterpart of native sf_extract_roi_descriptor and Web Studio."""
    if width <= 0 or height <= 0 or row_stride < width * 4:
        raise ValueError("Invalid image dimensions or stride")
    raw_luma: list[int] = []
    for y in range(8):
        for x in range(8):
            r, g, b = _sample_rgba(rgba, width, height, row_stride, roi, x, y, 8, 8)
            raw_luma.append(_pixel_luma(r, g, b))
    mean = sum(raw_luma) // 64
    luma = [_clamp_int(v - mean + 128, 0, 255) for v in raw_luma]

    dhash = 0
    for y in range(8):
        for x in range(8):
            lr, lg, lb = _sample_rgba(rgba, width, height, row_stride, roi, x, y, 9, 8)
            rr, rg, rb = _sample_rgba(rgba, width, height, row_stride, roi, x + 1, y, 9, 8)
            if _pixel_luma(lr, lg, lb) < _pixel_luma(rr, rg, rb):
                dhash |= 1 << (y * 8 + x)

    chroma: list[int] = []
    for y in range(4):
        for x in range(4):
            r, g, b = _sample_rgba(rgba, width, height, row_stride, roi, x, y, 4, 4)
            cb = _clamp_int(128 + ((-43 * r - 85 * g + 128 * b) >> 8), 0, 255)
            cr = _clamp_int(128 + ((128 * r - 107 * g - 21 * b) >> 8), 0, 255)
            chroma.extend((cb, cr))

    return {
        "dhash": f"{dhash:016x}",
        "luma": luma,
        "chroma": chroma,
        "active_mask": "0000000000000000",
    }


def build_sfpack_directory(
    output_dir: Path,
    pack_meta: dict[str, Any],
    pipeline: dict[str, Any],
    *,
    rules_lua: str | None = None,
    extra_files: dict[str, bytes] | None = None,
    run_lua_stress: bool = False,
) -> ValidationReport:
    output_dir.mkdir(parents=True, exist_ok=True)
    (output_dir / "pack.json").write_text(
        json.dumps(pack_meta, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    (output_dir / "pipeline.json").write_text(
        json.dumps(pipeline, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    if rules_lua is not None:
        (output_dir / "rules.lua").write_text(rules_lua.rstrip() + "\n", encoding="utf-8")
    if extra_files:
        for rel, content in extra_files.items():
            if not is_safe_pack_relpath(rel) or rel in {"pack.json", "pipeline.json", "manifest.sha256"}:
                raise ValueError(f"Unsafe or reserved extra file path: {rel}")
            target = output_dir / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(content)

    manifest = compute_manifest(output_dir)
    (output_dir / "manifest.sha256").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    return verify_sfpack_directory(output_dir, run_lua_stress=run_lua_stress)


def build_sfpack_zip(
    source_dir: Path,
    zip_path: Path,
    *,
    run_lua_stress: bool = False,
) -> ValidationReport:
    dir_report = verify_sfpack_directory(source_dir, run_lua_stress=run_lua_stress)
    if not dir_report.ok:
        return dir_report
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for path in sorted(source_dir.rglob("*")):
            if not path.is_file():
                continue
            rel = path.relative_to(source_dir).as_posix()
            info = zipfile.ZipInfo(rel, date_time=(2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            zf.writestr(info, path.read_bytes())
    return verify_sfpack_archive(zip_path, run_lua_stress=run_lua_stress)


def export_yolox_training_recipe(
    *,
    pack_id: str,
    game_name: str,
    classes: list[str],
    roi: list[float],
    input_size: int = 320,
    output_dir: Path,
) -> tuple[Path, Path]:
    """Export a zero-server-GPU training recipe JSON + Colab/ModelScope Jupyter notebook."""
    output_dir.mkdir(parents=True, exist_ok=True)
    recipe = {
        "schema_version": SFPACK_SCHEMA_VERSION,
        "pack_id": pack_id,
        "game_name": game_name,
        "detector_family": "yolox-nano-ncnn",
        "input_size": input_size,
        "classes": classes,
        "roi": roi,
        "export_targets": ["onnx", "ncnn"],
        "privacy_reminder": "Keep raw player screenshots private; only upload the compiled .sfpack weights/config.",
    }
    recipe_path = output_dir / f"{pack_id}-yolox-recipe.json"
    recipe_path.write_text(json.dumps(recipe, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    notebook = {
        "nbformat": 4,
        "nbformat_minor": 5,
        "metadata": {
            "kernelspec": {"display_name": "Python 3", "language": "python", "name": "python3"},
            "language_info": {"name": "python", "version": "3.10"},
        },
        "cells": [
            {
                "cell_type": "markdown",
                "metadata": {},
                "source": [
                    f"# 听野 SenseField · {game_name} 零服务器算力 YOLOX-ncnn 训练配方\n\n",
                    "本笔记本可直接运行在 **魔搭 ModelScope 免费 GPU**、**Google Colab** 或你的 **本机 NVIDIA GPU** 上。\n",
                    "- 原始游戏截图仅留在你自己的训练环境中，不会上传到听野服务器。\n",
                    "- 训练完成后会自动导出 ncnn `.param`/`.bin` 并打包成可扫码导入手机的 `.sfpack`。\n",
                ],
            },
            {
                "cell_type": "code",
                "execution_count": None,
                "metadata": {},
                "outputs": [],
                "source": [
                    "import json\n",
                    f"RECIPE = {json.dumps(recipe, ensure_ascii=False, indent=2)}\n",
                    "print('Loaded SenseField recipe for:', RECIPE['game_name'], 'classes:', RECIPE['classes'])\n",
                ],
            },
            {
                "cell_type": "code",
                "execution_count": None,
                "metadata": {},
                "outputs": [],
                "source": [
                    "# Step 1: Clone SenseField training tooling and prepare your COCO dataset directory\n",
                    "# !git clone https://github.com/ld0574/SenseField.git\n",
                    "# !python3 SenseField/training/train_yolox_minimap.py --help\n",
                    "# Step 2: Convert trained checkpoint to ncnn and verify numerical parity\n",
                    "# !python3 SenseField/training/convert_yolox_ncnn.py --help\n",
                    "# !python3 SenseField/training/verify_yolox_ncnn.py --help\n",
                    "# Step 3: Pack compiled model + pipeline.json into <pack_id>.sfpack and import to SenseField Web Studio / App\n",
                ],
            },
        ],
    }
    nb_path = output_dir / f"{pack_id}-train-colab-modelscope.ipynb"
    nb_path.write_text(json.dumps(notebook, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return recipe_path, nb_path
