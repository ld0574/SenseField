import type { NormalizedRect, RoiDescriptor } from './descriptor.ts';
import { buildZipArchive, sha256Hex, type ZipInputFile } from './zip.ts';

export type PrimitiveType = 'yolox_detect' | 'roi_state' | 'roi_ocr';
export type OrientationType = 'landscape' | 'portrait' | 'any';

export interface GamePreset {
  packId: string;
  gameName: string;
  packageName: string;
  orientation: OrientationType;
  recommendedPrimitives: PrimitiveType[];
  defaultSummary: string;
}

export const TOP10_GAME_PRESETS: GamePreset[] = [
  {
    packId: 'doudizhu-turn-ocr',
    gameName: '欢乐斗地主',
    packageName: 'com.qqgame.hlddz',
    orientation: 'landscape',
    recommendedPrimitives: ['roi_state', 'roi_ocr'],
    defaultSummary: '监测出牌与叫地主按钮状态，并在倒计时剩余五秒内语音和震动提醒。',
  },
  {
    packId: 'happymj-turn-helper',
    gameName: '欢乐麻将',
    packageName: 'com.qqgame.happymj',
    orientation: 'landscape',
    recommendedPrimitives: ['roi_state', 'roi_ocr'],
    defaultSummary: '识别轮到自己出牌及碰吃杠胡按钮出现，用语音和亮框标出操作区。',
  },
  {
    packId: 'lolm-minimap-radar',
    gameName: '英雄联盟手游',
    packageName: 'com.tencent.lolm',
    orientation: 'landscape',
    recommendedPrimitives: ['yolox_detect'],
    defaultSummary: '识别小地图已显形的敌方头像，以左右方位音效与语音提醒附近动向。',
  },
  {
    packId: 'jcc-shop-ocr',
    gameName: '金铲铲之战',
    packageName: 'com.tencent.jkchess',
    orientation: 'landscape',
    recommendedPrimitives: ['roi_state', 'roi_ocr'],
    defaultSummary: '低频朗读备战倒计时与金币利息变化，并用高对比度亮框提示商店区域。',
  },
  {
    packId: 'peacekeeper-zone-ocr',
    gameName: '和平精英',
    packageName: 'com.tencent.tmgp.pubgmhd',
    orientation: 'landscape',
    recommendedPrimitives: ['yolox_detect', 'roi_ocr'],
    defaultSummary: '识别小地图可见方位标识与毒圈倒计时文字，辅助听清缩圈与附近信号。',
  },
  {
    packId: 'hok-custom-radar',
    gameName: '王者荣耀',
    packageName: 'com.tencent.tmgp.sgame',
    orientation: 'landscape',
    recommendedPrimitives: ['yolox_detect'],
    defaultSummary: '识别小地图可见敌方标记并提供八方位声音与触觉提示。',
  },
];

export interface StateTemplateDraft {
  id: string;
  label: string;
  speech: string;
  roiName: string;
  roi: NormalizedRect;
  descriptor: RoiDescriptor;
}

export interface OcrWatcherDraft {
  id: string;
  roiName: string;
  roi: NormalizedRect;
  minIntervalMs: number;
  speechTemplate: string;
}

export interface StudioPackDraft {
  packId: string;
  version: string;
  name: string;
  gameName: string;
  packageName: string;
  orientation: OrientationType;
  summary: string;
  author: string;
  primitives: PrimitiveType[];
  useOverlayHighlight: boolean;
  stateTemplates: StateTemplateDraft[];
  ocrWatchers: OcrWatcherDraft[];
  detectorRoi: NormalizedRect;
  detectorClasses: string[];
  rulesLua: string;
}

const FORBIDDEN_LUA_IDENTS = new Set([
  'io', 'os', 'package', 'debug', 'coroutine', 'require', 'dofile', 'loadfile',
  'load', 'loadstring', 'getmetatable', 'setmetatable', 'rawget', 'rawset',
  'rawequal', 'rawlen', 'collectgarbage', '_G', '_ENV', 'setfenv', 'getfenv', 'ffi',
]);

const FORBIDDEN_WORDING = [
  ['自', '动', '执', '行'].join(''),
  ['自', '动', '点', '击'].join(''),
  ['帮', '你', '点'].join(''),
  ['代', '打'].join(''),
  ['自', '动', '过', '关'].join(''),
  ['自', '动', '连', '招'].join(''),
  ['替', '你', '操', '作'].join(''),
  ['胜', '率'].join(''),
  ['上', '分'].join(''),
  ['躺', '赢'].join(''),
  ['代', '练'].join(''),
];

export function checkForbiddenWording(text: string): string[] {
  return FORBIDDEN_WORDING.filter((w) => text.includes(w));
}

export function auditLuaStatic(source: string): string[] {
  const errors: string[] = [];
  if (!source.trim()) return ['rules.lua 不能为空'];
  if (source.includes('\0') || source.startsWith('\u001bLua')) {
    errors.push('禁止上传二进制 Lua 字节码');
  }
  const withoutLineComments = source.replace(/--[^\n]*/g, '');
  const strings: string[] = [];
  const codeOnly = withoutLineComments.replace(/(["'])(?:\\.|(?!\1).)*\1/g, (m) => {
    strings.push(m.slice(1, -1));
    return ' ';
  });
  if (!/\bfunction\s+on_frame\s*\(/.test(codeOnly)) {
    errors.push('必须定义 function on_frame(obs, state)');
  }
  const identRegex = /(?<![.:A-Za-z0-9_])([A-Za-z_][A-Za-z0-9_]*)\b/g;
  for (const match of codeOnly.matchAll(identRegex)) {
    if (FORBIDDEN_LUA_IDENTS.has(match[1])) {
      errors.push(`禁止调用受限全局符号：${match[1]}`);
    }
  }
  if (/\bstring\s*\.\s*dump\b/.test(codeOnly)) {
    errors.push('禁止调用 string.dump');
  }
  for (const s of strings) {
    const hits = checkForbiddenWording(s);
    if (hits.length) errors.push(`提示文案包含违规执行词：${hits.join('、')}`);
  }
  return [...new Set(errors)];
}

export function generateDefaultLua(draft: StudioPackDraft): string {
  const lines = [
    `-- ${draft.gameName} · 听野纯沙盒 Lua 规则（只读可见画面，不执行触控）`,
    'function on_frame(obs, state)',
    '    local out = {}',
  ];
  if (draft.primitives.includes('roi_state')) {
    lines.push(
      '    for _, s in ipairs(obs.states) do',
      '        if s.triggered and s.label ~= "" then',
      '            out[#out + 1] = {',
      '                kind = "state",',
      '                text = s.label,',
      '                direction = 0,',
      '                haptic = 2,',
      '                tone = 2,',
      '                priority = 80,',
      '                cooldown_ms = 2000,',
      '                ttl_ms = 3000',
      '            }',
      '        end',
      '    end',
    );
  }
  if (draft.primitives.includes('roi_ocr')) {
    lines.push(
      '    for _, o in ipairs(obs.ocr) do',
      '        if o.triggered and o.text ~= "" then',
      '            out[#out + 1] = {',
      '                kind = "ocr",',
      '                text = o.text,',
      '                direction = 0,',
      '                haptic = 1,',
      '                tone = 1,',
      '                priority = 75,',
      '                cooldown_ms = 2000,',
      '                ttl_ms = 3000',
      '            }',
      '        end',
      '    end',
    );
  }
  if (draft.primitives.includes('yolox_detect')) {
    lines.push(
      '    for _, d in ipairs(obs.detections) do',
      '        if d.confidence >= 0.65 and d.sector >= 1 and d.sector <= 8 then',
      '            out[#out + 1] = {',
      '                kind = "radar",',
      '                text = d.label .. "接近",',
      '                direction = d.sector,',
      '                pan = d.pan,',
      '                haptic = 2,',
      '                tone = 2,',
      '                priority = 85,',
      '                cooldown_ms = 2500,',
      '                ttl_ms = 2000',
      '            }',
      '            break',
      '        end',
      '    end',
    );
  }
  lines.push('    return out', 'end', '');
  return lines.join('\n');
}

export async function compileSfPackArchive(draft: StudioPackDraft): Promise<{
  zipBytes: Uint8Array;
  archiveSha256: string;
  fileCount: number;
  errors: string[];
}> {
  const errors: string[] = [];
  if (!/^[a-z][a-z0-9-]{1,63}$/.test(draft.packId)) {
    errors.push('能力包 ID 需以小写字母开头，仅含小写字母、数字和连字符');
  }
  if (!/^[a-zA-Z][a-zA-Z0-9_]*(\.[a-zA-Z][a-zA-Z0-9_]*)+$/.test(draft.packageName)) {
    errors.push('Android 包名格式无效（例如 com.qqgame.hlddz）');
  }
  for (const [label, text] of [['名称', draft.name], ['简介', draft.summary], ['游戏名', draft.gameName]]) {
    if (!text.trim()) errors.push(`${label}不能为空`);
    const hits = checkForbiddenWording(text);
    if (hits.length) errors.push(`${label}包含违规执行词：${hits.join('、')}`);
  }
  if (draft.primitives.length === 0) errors.push('请至少选择一种 CV 感知模板');

  const luaSource = draft.rulesLua.trim() ? draft.rulesLua : generateDefaultLua(draft);
  errors.push(...auditLuaStatic(luaSource));
  if (errors.length) {
    return { zipBytes: new Uint8Array(), archiveSha256: '', fileCount: 0, errors };
  }

  const rois: Record<string, NormalizedRect> = {};
  const stateWatchers: Array<Record<string, unknown>> = [];
  const ocrWatchers: Array<Record<string, unknown>> = [];
  const detectors: Array<Record<string, unknown>> = [];

  if (draft.primitives.includes('roi_state')) {
    const grouped = new Map<string, StateTemplateDraft[]>();
    for (const tpl of draft.stateTemplates) {
      rois[tpl.roiName] = tpl.roi;
      const list = grouped.get(tpl.roiName) ?? [];
      list.push(tpl);
      grouped.set(tpl.roiName, list);
    }
    if (grouped.size === 0) {
      rois['state_roi_1'] = [0.34, 0.56, 0.32, 0.12];
      stateWatchers.push({
        id: 'state_roi_1',
        roi: 'state_roi_1',
        confirm_frames: 2,
        cooldown_ms: 2000,
        trigger_mode: 'on_enter',
        templates: [],
      });
    } else {
      for (const [roiName, templates] of grouped) {
        stateWatchers.push({
          id: roiName,
          roi: roiName,
          confirm_frames: 2,
          cooldown_ms: 2000,
          trigger_mode: 'on_enter',
          templates: templates.map((t, idx) => ({
            state_id: idx + 1,
            label: t.label,
            speech: t.speech,
            dhash: t.descriptor.dhash,
            luma: t.descriptor.luma,
            chroma: t.descriptor.chroma,
            active_mask: t.descriptor.active_mask,
          })),
        });
      }
    }
  }

  if (draft.primitives.includes('roi_ocr')) {
    const list = draft.ocrWatchers.length > 0
      ? draft.ocrWatchers
      : [{
          id: 'ocr_roi_1',
          roiName: 'ocr_roi_1',
          roi: [0.44, 0.04, 0.14, 0.08] as NormalizedRect,
          minIntervalMs: 500,
          speechTemplate: '{text}',
        }];
    for (const w of list) {
      rois[w.roiName] = w.roi;
      ocrWatchers.push({
        id: w.id,
        roi: w.roiName,
        min_interval_ms: Math.max(250, Math.round(w.minIntervalMs)),
        confirm_frames: 2,
        cooldown_ms: 2000,
        speech_template: w.speechTemplate,
      });
    }
  }

  if (draft.primitives.includes('yolox_detect')) {
    rois['detector_roi'] = draft.detectorRoi;
    detectors.push({
      id: 'yolox_detector',
      roi: 'detector_roi',
      input_size: 320,
      confidence: 0.65,
      nms: 0.5,
      classes: draft.detectorClasses.length ? draft.detectorClasses : ['enemy', 'player'],
    });
  }

  const permissions = ['media_projection', 'vibrate'];
  if (draft.useOverlayHighlight) permissions.push('overlay');

  const sampleCues = draft.stateTemplates.slice(0, 3).map((t) => ({
    text: t.speech || t.label,
    direction: 0,
    haptic: 2,
    tone: 2,
  }));
  if (sampleCues.length === 0) {
    sampleCues.push({ text: `${draft.gameName}关键状态已触发`, direction: 0, haptic: 1, tone: 1 });
  }

  const packJson = {
    schema_version: 1,
    pack_id: draft.packId,
    version: draft.version || '0.1.0',
    name: draft.name,
    game_name: draft.gameName,
    target_packages: [draft.packageName],
    orientation: draft.orientation,
    summary: draft.summary,
    author: draft.author || '社区共创者',
    trust_tier: 'local_self_test',
    min_engine_version: 1,
    primitives: draft.primitives,
    permissions,
    sample_cues: sampleCues,
  };

  const pipelineJson = {
    schema_version: 1,
    rois,
    detectors,
    state_watchers: stateWatchers,
    ocr_watchers: ocrWatchers,
  };

  const encoder = new TextEncoder();
  const payloadFiles: ZipInputFile[] = [
    { path: 'pack.json', bytes: encoder.encode(JSON.stringify(packJson, null, 2) + '\n') },
    { path: 'pipeline.json', bytes: encoder.encode(JSON.stringify(pipelineJson, null, 2) + '\n') },
    { path: 'rules.lua', bytes: encoder.encode(luaSource.trimEnd() + '\n') },
  ];

  const manifestFiles = [];
  for (const f of payloadFiles) {
    manifestFiles.push({
      path: f.path,
      bytes: f.bytes.length,
      sha256: await sha256Hex(f.bytes),
    });
  }
  const manifestBytes = encoder.encode(
    JSON.stringify({ schema_version: 1, files: manifestFiles }, null, 2) + '\n',
  );
  const allFiles = [...payloadFiles, { path: 'manifest.sha256', bytes: manifestBytes }];
  const zipBytes = buildZipArchive(allFiles);
  return {
    zipBytes,
    archiveSha256: await sha256Hex(zipBytes),
    fileCount: allFiles.length,
    errors: [],
  };
}

export function buildYoloxFreeGpuNotebook(draft: StudioPackDraft): string {
  const recipe = {
    schema_version: 1,
    pack_id: draft.packId,
    game_name: draft.gameName,
    detector_family: 'yolox-nano-ncnn',
    input_size: 320,
    classes: draft.detectorClasses.length ? draft.detectorClasses : ['enemy', 'player'],
    roi: draft.detectorRoi,
  };
  const nb = {
    nbformat: 4,
    nbformat_minor: 5,
    metadata: {
      kernelspec: { display_name: 'Python 3', language: 'python', name: 'python3' },
      language_info: { name: 'python', version: '3.10' },
    },
    cells: [
      {
        cell_type: 'markdown',
        metadata: {},
        source: [
          `# 听野 SenseField · ${draft.gameName} 免费 GPU 训练配方（魔搭 / Google Colab / 本机 GPU）\n\n`,
          '本笔记本使用创作者自有算力或第三方免费 GPU，原始游戏截图不上传至听野服务器。\n',
        ],
      },
      {
        cell_type: 'code',
        execution_count: null,
        metadata: {},
        outputs: [],
        source: [
          'import json\n',
          `RECIPE = ${JSON.stringify(recipe, null, 2)}\n`,
          'print("SenseField YOLOX Recipe:", RECIPE["game_name"], RECIPE["classes"])\n',
        ],
      },
      {
        cell_type: 'code',
        execution_count: null,
        metadata: {},
        outputs: [],
        source: [
          '# 1. 克隆听野训练工具并指定你标注好的 COCO 数据集目录\n',
          '# !git clone https://github.com/ld0574/SenseField.git\n',
          '# !python3 SenseField/training/train_yolox_minimap.py --help\n',
          '# 2. 导出 ncnn 权重并校验数值一致性\n',
          '# !python3 SenseField/training/convert_yolox_ncnn.py --help\n',
          '# 3. 使用 scripts/sfpack_cli.py pack 打包为 .sfpack 并回传到听野 App 自测或商店投稿\n',
        ],
      },
    ],
  };
  return JSON.stringify(nb, null, 2) + '\n';
}
