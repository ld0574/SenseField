"""Public declarative starter .sfpack templates (config + pure sandbox Lua, no private weights)."""

from __future__ import annotations

from pathlib import Path
from typing import Any

from .builder import build_sfpack_directory, build_sfpack_zip
from .schema import SFPACK_SCHEMA_VERSION, ValidationReport

HOK_RULES_LUA = """\
-- 王者荣耀小地图方位提醒（标准 .sfpack 规则示例）
local SECTOR_NAMES = {
    [1] = "右侧", [2] = "右上方", [3] = "上方", [4] = "左上方",
    [5] = "左侧", [6] = "左下方", [7] = "下方", [8] = "右下方"
}

function on_frame(obs, state)
    local now = obs.timestamp_ms or 0
    local last_cue = state.last_enemy_ms or -10000
    if now - last_cue < 2500 then
        return {}
    end
    local nearest = nil
    for _, d in ipairs(obs.detections) do
        if d.label == "enemy" and d.confidence >= 0.65 and d.sector >= 1 and d.sector <= 8 then
            if nearest == nil or d.distance < nearest.distance then
                nearest = d
            end
        end
    end
    if nearest == nil or nearest.distance > 0.32 then
        return {}
    end
    state.last_enemy_ms = now
    local dir_name = SECTOR_NAMES[nearest.sector] or "附近"
    return {
        {
            kind = "radar",
            text = dir_name .. "有敌人",
            direction = nearest.sector,
            pan = nearest.pan,
            haptic = 2,
            tone = 2,
            priority = 85,
            cooldown_ms = 2500,
            ttl_ms = 2000
        }
    }
end
"""

DOUDIZHU_RULES_LUA = """\
-- 欢乐斗地主：出牌轮次状态监测 + 倒计时 OCR 提醒（纯沙盒只读）
function on_frame(obs, state)
    local out = {}
    for _, s in ipairs(obs.states) do
        if s.watcher_id == "turn_badge" and s.triggered and s.label == "my_turn" then
            state.turn_seq = (state.turn_seq or 0) + 1
            out[#out + 1] = {
                kind = "state",
                text = "轮到你出牌",
                direction = 0,
                haptic = 2,
                tone = 2,
                priority = 82,
                cooldown_ms = 2000,
                ttl_ms = 3500,
                highlight = { x = 0.28, y = 0.66, w = 0.44, h = 0.14, label = "出牌操作区" }
            }
        elseif s.watcher_id == "turn_badge" and s.triggered and s.label == "call_landlord" then
            out[#out + 1] = {
                kind = "state",
                text = "轮到你叫地主",
                direction = 0,
                haptic = 1,
                tone = 1,
                priority = 78,
                cooldown_ms = 2500,
                ttl_ms = 3500
            }
        end
    end
    for _, o in ipairs(obs.ocr) do
        if o.watcher_id == "timer" and o.triggered then
            local sec = tonumber(string.match(o.text or "", "%d+"))
            if sec and sec >= 1 and sec <= 5 then
                out[#out + 1] = {
                    kind = "ocr",
                    text = "倒计时还剩" .. tostring(sec) .. "秒",
                    direction = 0,
                    haptic = 3,
                    tone = 3,
                    priority = 92,
                    cooldown_ms = 1500,
                    ttl_ms = 2000
                }
            end
        end
    end
    return out
end
"""

LOLM_RULES_LUA = """\
-- 英雄联盟手游：通用小地图雷达方位提醒（验证跨 MOBA 迁移）
local SECTOR_NAMES = {
    [1] = "右侧", [2] = "右上方", [3] = "上方", [4] = "左上方",
    [5] = "左侧", [6] = "左下方", [7] = "下方", [8] = "右下方"
}

function on_frame(obs, state)
    local now = obs.timestamp_ms or 0
    if now - (state.last_radar_ms or -10000) < 2800 then
        return {}
    end
    local best = nil
    for _, d in ipairs(obs.detections) do
        if d.label == "enemy" and d.confidence >= 0.62 and d.sector >= 1 and d.sector <= 8 then
            if best == nil or d.distance < best.distance then
                best = d
            end
        end
    end
    if best == nil or best.distance > 0.34 then
        return {}
    end
    state.last_radar_ms = now
    local where = SECTOR_NAMES[best.sector] or "附近"
    return {
        {
            kind = "radar",
            text = where .. "敌方接近",
            direction = best.sector,
            pan = best.pan,
            haptic = 2,
            tone = 2,
            priority = 84,
            cooldown_ms = 2800,
            ttl_ms = 2200
        }
    }
end
"""

JCC_RULES_LUA = """\
-- 金铲铲之战（16:9 校准版）：备战商店状态 + 阶段/倒计时/金币利息离线 OCR 播报
function on_frame(obs, state)
    local out = {}
    for _, s in ipairs(obs.states) do
        if s.watcher_id == "shop_ready" and s.triggered and s.label == "prep_phase" then
            out[#out + 1] = {
                kind = "state",
                text = "进入备战阶段，商店已展开",
                direction = 0,
                haptic = 1,
                tone = 1,
                priority = 72,
                cooldown_ms = 4000,
                ttl_ms = 3500,
                highlight = { x = 0.140, y = 0.805, w = 0.725, h = 0.185, label = "商店卡牌区" }
            }
        end
    end
    for _, o in ipairs(obs.ocr) do
        if o.watcher_id == "stage_counter" and o.triggered then
            local a, b = string.match(o.text or "", "(%d+)%-(%d+)")
            if a and b then
                local stage_str = a .. "-" .. b
                if state.last_stage ~= stage_str then
                    state.last_stage = stage_str
                    out[#out + 1] = {
                        kind = "ocr",
                        text = "当前阶段" .. stage_str,
                        direction = 0,
                        haptic = 1,
                        tone = 1,
                        priority = 68,
                        cooldown_ms = 4000,
                        ttl_ms = 3000
                    }
                end
            end
        elseif o.watcher_id == "gold_counter" and o.triggered then
            local gold = tonumber(string.match(o.text or "", "%d+"))
            if gold and gold >= 0 and gold <= 200 then
                if gold >= 50 and (state.last_interest_announced or 0) < 50 then
                    out[#out + 1] = {
                        kind = "ocr",
                        text = "金币已满五十，吃满利息",
                        direction = 0,
                        haptic = 1,
                        tone = 1,
                        priority = 70,
                        cooldown_ms = 5000,
                        ttl_ms = 3000
                    }
                elseif state.last_gold ~= gold and gold > 0 then
                    out[#out + 1] = {
                        kind = "ocr",
                        text = "当前金币" .. tostring(gold),
                        direction = 0,
                        haptic = 0,
                        tone = 1,
                        priority = 55,
                        cooldown_ms = 3000,
                        ttl_ms = 2500
                    }
                end
                state.last_interest_announced = gold
                state.last_gold = gold
            end
        elseif o.watcher_id == "round_timer" and o.triggered then
            local sec = tonumber(string.match(o.text or "", "%d+"))
            if sec and sec >= 1 and sec <= 5 then
                out[#out + 1] = {
                    kind = "ocr",
                    text = "备战还剩" .. tostring(sec) .. "秒",
                    direction = 0,
                    haptic = 2,
                    tone = 2,
                    priority = 88,
                    cooldown_ms = 1800,
                    ttl_ms = 2000
                }
            elseif sec and sec >= 6 and sec <= 35 and state.last_round_start_stage ~= (state.last_stage or "init") then
                state.last_round_start_stage = state.last_stage or "init"
                out[#out + 1] = {
                    kind = "ocr",
                    text = "本回合倒计时" .. tostring(sec) .. "秒",
                    direction = 0,
                    haptic = 0,
                    tone = 1,
                    priority = 60,
                    cooldown_ms = 3000,
                    ttl_ms = 2500
                }
            end
        end
    end
    return out
end
"""


STARTER_TEMPLATES: dict[str, dict[str, Any]] = {
    "honor-of-kings-radar": {
        "pack": {
            "schema_version": SFPACK_SCHEMA_VERSION,
            "pack_id": "honor-of-kings-radar",
            "version": "1.0.0",
            "name": "王者荣耀 · 小地图雷达",
            "game_name": "王者荣耀",
            "target_packages": ["com.tencent.tmgp.sgame"],
            "orientation": "landscape",
            "summary": "端侧识别小地图可见敌方标记，用方位短音、简短语音与触觉提醒附近动向，不猜测草丛隐藏信息。",
            "author": "听野 SenseField 官方",
            "trust_tier": "official",
            "min_engine_version": 1,
            "primitives": ["yolox_detect"],
            "permissions": ["media_projection", "vibrate"],
            "sample_cues": [
                {"text": "左上方有敌人", "direction": 4, "haptic": 2, "tone": 2},
                {"text": "右侧有敌人", "direction": 1, "haptic": 2, "tone": 2},
            ],
        },
        "pipeline": {
            "schema_version": SFPACK_SCHEMA_VERSION,
            "rois": {
                "minimap": [0.023, 0.0, 0.19, 0.388],
                "minimap_direction": [0.05, 0.0, 0.144, 0.322],
            },
            "detectors": [
                {
                    "id": "minimap_yolox",
                    "roi": "minimap",
                    "direction_roi": "minimap_direction",
                    "input_size": 320,
                    "confidence": 0.65,
                    "nms": 0.5,
                    "classes": ["enemy", "player"],
                }
            ],
            "state_watchers": [],
            "ocr_watchers": [],
        },
        "rules_lua": HOK_RULES_LUA,
    },
    "doudizhu-turn-ocr": {
        "pack": {
            "schema_version": SFPACK_SCHEMA_VERSION,
            "pack_id": "doudizhu-turn-ocr",
            "version": "1.0.0",
            "name": "欢乐斗地主 · 轮次与倒计时",
            "game_name": "欢乐斗地主",
            "target_packages": ["com.qqgame.hlddz"],
            "orientation": "landscape",
            "summary": "监测出牌与叫地主按钮状态，并在倒计时剩余五秒内语音和震动提醒，高亮提示操作区域。",
            "author": "听野 SenseField 官方",
            "trust_tier": "official",
            "min_engine_version": 1,
            "primitives": ["roi_state", "roi_ocr"],
            "permissions": ["media_projection", "overlay", "vibrate"],
            "sample_cues": [
                {"text": "轮到你出牌", "direction": 0, "haptic": 2, "tone": 2},
                {"text": "倒计时还剩4秒", "direction": 0, "haptic": 3, "tone": 3},
            ],
        },
        "pipeline": {
            "schema_version": SFPACK_SCHEMA_VERSION,
            "rois": {
                "turn_badge": [0.34, 0.56, 0.32, 0.12],
                "timer": [0.46, 0.44, 0.08, 0.10],
            },
            "detectors": [],
            "state_watchers": [
                {
                    "id": "turn_badge",
                    "roi": "turn_badge",
                    "confirm_frames": 2,
                    "cooldown_ms": 2000,
                    "trigger_mode": "on_enter",
                    "templates": [],
                }
            ],
            "ocr_watchers": [
                {
                    "id": "timer",
                    "roi": "timer",
                    "min_interval_ms": 500,
                    "confirm_frames": 1,
                    "cooldown_ms": 1500,
                    "speech_template": "倒计时还剩{text}秒",
                }
            ],
        },
        "rules_lua": DOUDIZHU_RULES_LUA,
    },
    "lolm-minimap-radar": {
        "pack": {
            "schema_version": SFPACK_SCHEMA_VERSION,
            "pack_id": "lolm-minimap-radar",
            "version": "1.0.0",
            "name": "英雄联盟手游 · 小地图雷达",
            "game_name": "英雄联盟手游",
            "target_packages": ["com.tencent.lolm"],
            "orientation": "landscape",
            "summary": "复用通用小地图目标检测与八方位追踪，把视野外已显形的敌方动向转为方位音效与语音。",
            "author": "听野 SenseField 官方",
            "trust_tier": "community_beta",
            "min_engine_version": 1,
            "primitives": ["yolox_detect"],
            "permissions": ["media_projection", "vibrate"],
            "sample_cues": [
                {"text": "左侧敌方接近", "direction": 5, "haptic": 2, "tone": 2},
            ],
        },
        "pipeline": {
            "schema_version": SFPACK_SCHEMA_VERSION,
            "rois": {
                "minimap": [0.015, 0.015, 0.185, 0.36],
                "minimap_direction": [0.025, 0.025, 0.165, 0.33],
            },
            "detectors": [
                {
                    "id": "minimap_yolox",
                    "roi": "minimap",
                    "direction_roi": "minimap_direction",
                    "input_size": 320,
                    "confidence": 0.62,
                    "nms": 0.5,
                    "classes": ["enemy", "player"],
                }
            ],
            "state_watchers": [],
            "ocr_watchers": [],
        },
        "rules_lua": LOLM_RULES_LUA,
    },
    "jcc-shop-ocr": {
        "pack": {
            "schema_version": SFPACK_SCHEMA_VERSION,
            "pack_id": "jcc-shop-ocr",
            "version": "1.0.0",
            "name": "金铲铲之战 · 备战与利息朗读",
            "game_name": "金铲铲之战",
            "target_packages": ["com.tencent.jkchess"],
            "orientation": "landscape",
            "summary": "低频读取备战倒计时与金币利息变化，进入备战阶段时用亮框标出商店区域并语音提示。",
            "author": "听野 SenseField 官方",
            "trust_tier": "community_beta",
            "min_engine_version": 1,
            "primitives": ["roi_state", "roi_ocr"],
            "permissions": ["media_projection", "overlay", "vibrate"],
            "sample_cues": [
                {"text": "进入备战阶段", "direction": 0, "haptic": 1, "tone": 1},
                {"text": "金币已满五十，吃满利息", "direction": 0, "haptic": 1, "tone": 1},
            ],
        },
        "pipeline": {
            "schema_version": SFPACK_SCHEMA_VERSION,
            "rois": {
                "shop_ready": [0.145, 0.900, 0.098, 0.084],
                "stage_counter": [0.340, 0.008, 0.055, 0.038],
                "round_timer": [0.605, 0.008, 0.068, 0.040],
                "gold_counter": [0.490, 0.778, 0.048, 0.042],
            },
            "detectors": [],
            "state_watchers": [
                {
                    "id": "shop_ready",
                    "roi": "shop_ready",
                    "max_dhash_distance": 14,
                    "max_luma_mae": 0.14,
                    "max_chroma_mae": 0.08,
                    "confirm_frames": 2,
                    "cooldown_ms": 4000,
                    "trigger_mode": "on_enter",
                    "templates": [
                        {
                            "state_id": 1,
                            "label": "prep_phase",
                            "speech": "进入备战阶段，商店已展开",
                            "dhash": "e1b979b92e596e92",
                            "active_mask": "0000000000000000",
                            "luma": [
                                185, 184, 183, 181, 180, 180, 180, 183,
                                108, 99, 104, 112, 98, 131, 153, 135,
                                100, 238, 103, 108, 91, 110, 255, 201,
                                106, 71, 101, 105, 120, 111, 121, 168,
                                97, 101, 101, 103, 109, 125, 128, 153,
                                102, 80, 101, 101, 105, 112, 223, 142,
                                103, 102, 101, 101, 103, 178, 117, 128,
                                105, 106, 106, 106, 106, 109, 119, 120,
                            ],
                            "chroma": [
                                118, 127, 117, 130, 107, 133, 105, 135,
                                117, 132, 120, 128, 117, 130, 103, 133,
                                96, 138, 120, 127, 103, 135, 92, 140,
                                120, 128, 120, 127, 119, 128, 113, 132,
                            ],
                        }
                    ],
                }
            ],
            "ocr_watchers": [
                {
                    "id": "stage_counter",
                    "roi": "stage_counter",
                    "mode": "bright_hud",
                    "allow_dash": True,
                    "min_interval_ms": 1000,
                    "confirm_frames": 2,
                    "cooldown_ms": 4000,
                    "speech_template": "当前阶段{text}",
                },
                {
                    "id": "round_timer",
                    "roi": "round_timer",
                    "mode": "bright_hud",
                    "allow_dash": False,
                    "min_interval_ms": 500,
                    "confirm_frames": 1,
                    "cooldown_ms": 1800,
                    "speech_template": "备战还剩{text}秒",
                },
                {
                    "id": "gold_counter",
                    "roi": "gold_counter",
                    "mode": "bright_hud",
                    "allow_dash": False,
                    "min_interval_ms": 1000,
                    "confirm_frames": 2,
                    "cooldown_ms": 3000,
                    "speech_template": "当前金币{text}",
                },
            ],
        },
        "rules_lua": JCC_RULES_LUA,
    },
}


def build_starter_pack(
    pack_id: str,
    out_dir: Path,
    *,
    zip_path: Path | None = None,
    run_lua_stress: bool = True,
) -> ValidationReport:
    if pack_id not in STARTER_TEMPLATES:
        raise KeyError(f"Unknown starter pack: {pack_id}")
    spec = STARTER_TEMPLATES[pack_id]
    report = build_sfpack_directory(
        out_dir,
        spec["pack"],
        spec["pipeline"],
        rules_lua=spec["rules_lua"],
        run_lua_stress=run_lua_stress,
    )
    if not report.ok or zip_path is None:
        return report
    return build_sfpack_zip(out_dir, zip_path, run_lua_stress=run_lua_stress)
