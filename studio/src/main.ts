import './style.css';
import { extractRoiDescriptorRgba, type NormalizedRect } from './descriptor';
import {
  TOP10_GAME_PRESETS,
  auditLuaStatic,
  buildYoloxFreeGpuNotebook,
  compileSfPackArchive,
  generateDefaultLua,
  type OcrWatcherDraft,
  type PrimitiveType,
  type StateTemplateDraft,
  type StudioPackDraft,
} from './sfpack';

const presetList = document.querySelector<HTMLElement>('#preset-list')!;
const gameNameInput = document.querySelector<HTMLInputElement>('#game-name')!;
const packNameInput = document.querySelector<HTMLInputElement>('#pack-name')!;
const packIdInput = document.querySelector<HTMLInputElement>('#pack-id')!;
const pkgInput = document.querySelector<HTMLInputElement>('#package-name')!;
const authorInput = document.querySelector<HTMLInputElement>('#author-name')!;
const orientationSelect = document.querySelector<HTMLSelectElement>('#orientation')!;
const summaryInput = document.querySelector<HTMLTextAreaElement>('#pack-summary')!;
const primState = document.querySelector<HTMLInputElement>('#prim-state')!;
const primOcr = document.querySelector<HTMLInputElement>('#prim-ocr')!;
const primYolox = document.querySelector<HTMLInputElement>('#prim-yolox')!;
const useOverlay = document.querySelector<HTMLInputElement>('#use-overlay')!;

const screenshotInput = document.querySelector<HTMLInputElement>('#screenshot-input')!;
const demoCanvasBtn = document.querySelector<HTMLButtonElement>('#demo-canvas-btn')!;
const canvas = document.querySelector<HTMLCanvasElement>('#roi-canvas')!;
const ctx = canvas.getContext('2d')!;
const roiReadout = document.querySelector<HTMLElement>('#roi-readout')!;
const stateLabelInput = document.querySelector<HTMLInputElement>('#state-label')!;
const stateSpeechInput = document.querySelector<HTMLInputElement>('#state-speech')!;
const compiledItems = document.querySelector<HTMLElement>('#compiled-items')!;
const luaEditor = document.querySelector<HTMLTextAreaElement>('#lua-editor')!;
const auditOutput = document.querySelector<HTMLElement>('#audit-output')!;
const exportOutput = document.querySelector<HTMLElement>('#export-output')!;

let baseImage: HTMLImageElement | null = null;
let currentRoi: NormalizedRect = [0.34, 0.56, 0.32, 0.14];
let detectorRoi: NormalizedRect = [0.02, 0.02, 0.2, 0.36];
let dragStart: { x: number; y: number } | null = null;
const stateTemplates: StateTemplateDraft[] = [];
const ocrWatchers: OcrWatcherDraft[] = [];

function currentDraft(): StudioPackDraft {
  const primitives: PrimitiveType[] = [];
  if (primState.checked) primitives.push('roi_state');
  if (primOcr.checked) primitives.push('roi_ocr');
  if (primYolox.checked) primitives.push('yolox_detect');
  return {
    packId: packIdInput.value.trim(),
    version: '0.1.0',
    name: packNameInput.value.trim(),
    gameName: gameNameInput.value.trim(),
    packageName: pkgInput.value.trim(),
    orientation: orientationSelect.value as StudioPackDraft['orientation'],
    summary: summaryInput.value.trim(),
    author: authorInput.value.trim(),
    primitives,
    useOverlayHighlight: useOverlay.checked,
    stateTemplates,
    ocrWatchers,
    detectorRoi,
    detectorClasses: ['enemy', 'player'],
    rulesLua: luaEditor.value,
  };
}

function drawSyntheticScene() {
  ctx.fillStyle = '#18323a';
  ctx.fillRect(0, 0, canvas.width, canvas.height);
  ctx.fillStyle = '#234a54';
  ctx.fillRect(24, 24, 180, 180);
  ctx.fillStyle = '#f0c6b2';
  ctx.font = 'bold 20px sans-serif';
  ctx.fillText('小地图区', 68, 120);
  ctx.fillStyle = '#e6b83c';
  ctx.fillRect(326, 302, 307, 76);
  ctx.fillStyle = '#193139';
  ctx.font = 'bold 28px sans-serif';
  ctx.fillText('出牌 / 轮到你', 392, 350);
  ctx.fillStyle = '#ffffff';
  ctx.font = 'bold 30px monospace';
  ctx.fillText('04', 462, 260);
}

function redrawCanvas() {
  if (baseImage) {
    ctx.drawImage(baseImage, 0, 0, canvas.width, canvas.height);
  } else {
    drawSyntheticScene();
  }
  const [rx, ry, rw, rh] = currentRoi;
  ctx.strokeStyle = '#ffd54f';
  ctx.lineWidth = 4;
  ctx.strokeRect(rx * canvas.width, ry * canvas.height, rw * canvas.width, rh * canvas.height);
  roiReadout.textContent = `当前框选 ROI：[${currentRoi.map((v) => v.toFixed(3)).join(', ')}]`;
}

function renderCompiledList() {
  compiledItems.replaceChildren();
  for (const tpl of stateTemplates) {
    const el = document.createElement('div');
    el.className = 'compiled-chip';
    el.textContent = `[状态模板] ${tpl.label}（播报：“${tpl.speech}”）· dHash=${tpl.descriptor.dhash} · ROI=[${tpl.roi.map((v) => v.toFixed(2)).join(', ')}]`;
    compiledItems.append(el);
  }
  for (const ocr of ocrWatchers) {
    const el = document.createElement('div');
    el.className = 'compiled-chip';
    el.textContent = `[OCR 朗读区] ${ocr.id}（间隔 ${ocr.minIntervalMs}ms）· ROI=[${ocr.roi.map((v) => v.toFixed(2)).join(', ')}]`;
    compiledItems.append(el);
  }
}

function runAudit() {
  const errs = auditLuaStatic(luaEditor.value);
  auditOutput.classList.toggle('error', errs.length > 0);
  auditOutput.textContent = errs.length === 0
    ? '静态安全检查通过：已定义 on_frame(obs, state)，不含受限系统库或违规措辞。'
    : `未通过静态安全检查：${errs.join('；')}`;
}

function downloadBlob(bytes: Uint8Array | string, filename: string, mime: string) {
  const payload = typeof bytes === 'string'
    ? bytes
    : new Uint8Array(bytes).buffer;
  const blob = new Blob([payload], { type: mime });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  a.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

for (const preset of TOP10_GAME_PRESETS) {
  const btn = document.createElement('button');
  btn.type = 'button';
  btn.className = 'preset-btn';
  btn.textContent = preset.gameName;
  btn.addEventListener('click', () => {
    gameNameInput.value = preset.gameName;
    packIdInput.value = preset.packId;
    packNameInput.value = `${preset.gameName} · 听野辅助`;
    pkgInput.value = preset.packageName;
    orientationSelect.value = preset.orientation;
    summaryInput.value = preset.defaultSummary;
    primState.checked = preset.recommendedPrimitives.includes('roi_state');
    primOcr.checked = preset.recommendedPrimitives.includes('roi_ocr');
    primYolox.checked = preset.recommendedPrimitives.includes('yolox_detect');
    luaEditor.value = generateDefaultLua(currentDraft());
    runAudit();
  });
  presetList.append(btn);
}

screenshotInput.addEventListener('change', () => {
  const file = screenshotInput.files?.[0];
  if (!file) return;
  const img = new Image();
  const url = URL.createObjectURL(file);
  img.onload = () => {
    canvas.width = Math.min(img.naturalWidth, 1280);
    canvas.height = Math.round((img.naturalHeight / img.naturalWidth) * canvas.width);
    baseImage = img;
    redrawCanvas();
    URL.revokeObjectURL(url);
  };
  img.src = url;
});

demoCanvasBtn.addEventListener('click', () => {
  baseImage = null;
  canvas.width = 960;
  canvas.height = 540;
  redrawCanvas();
});

canvas.addEventListener('pointerdown', (ev) => {
  const rect = canvas.getBoundingClientRect();
  dragStart = {
    x: (ev.clientX - rect.left) / rect.width,
    y: (ev.clientY - rect.top) / rect.height,
  };
});

canvas.addEventListener('pointermove', (ev) => {
  if (!dragStart) return;
  const rect = canvas.getBoundingClientRect();
  const nx = Math.max(0, Math.min(1, (ev.clientX - rect.left) / rect.width));
  const ny = Math.max(0, Math.min(1, (ev.clientY - rect.top) / rect.height));
  const x = Math.min(dragStart.x, nx);
  const y = Math.min(dragStart.y, ny);
  const w = Math.max(0.02, Math.abs(nx - dragStart.x));
  const h = Math.max(0.02, Math.abs(ny - dragStart.y));
  currentRoi = [x, y, Math.min(w, 1 - x), Math.min(h, 1 - y)];
  redrawCanvas();
});

window.addEventListener('pointerup', () => { dragStart = null; });

document.querySelector('#add-state-btn')!.addEventListener('click', () => {
  // Draw clean frame without yellow selection overlay before sampling pixels!
  if (baseImage) ctx.drawImage(baseImage, 0, 0, canvas.width, canvas.height);
  else drawSyntheticScene();
  const imgData = ctx.getImageData(0, 0, canvas.width, canvas.height);
  const desc = extractRoiDescriptorRgba(imgData.data, canvas.width, canvas.height, canvas.width * 4, currentRoi);
  redrawCanvas();
  const idx = stateTemplates.length + 1;
  stateTemplates.push({
    id: `state_${idx}`,
    label: stateLabelInput.value.trim() || `state_${idx}`,
    speech: stateSpeechInput.value.trim() || `状态 ${idx}`,
    roiName: `state_roi_${idx}`,
    roi: [...currentRoi] as NormalizedRect,
    descriptor: desc,
  });
  renderCompiledList();
});

document.querySelector('#add-ocr-btn')!.addEventListener('click', () => {
  const idx = ocrWatchers.length + 1;
  ocrWatchers.push({
    id: `ocr_${idx}`,
    roiName: `ocr_roi_${idx}`,
    roi: [...currentRoi] as NormalizedRect,
    minIntervalMs: 500,
    speechTemplate: '{text}',
  });
  renderCompiledList();
});

document.querySelector('#set-detector-roi-btn')!.addEventListener('click', () => {
  detectorRoi = [...currentRoi] as NormalizedRect;
  primYolox.checked = true;
  exportOutput.textContent = `已更新 YOLOX 检测区域为 [${detectorRoi.map((v) => v.toFixed(3)).join(', ')}]。`;
});

document.querySelector('#gen-lua-btn')!.addEventListener('click', () => {
  luaEditor.value = generateDefaultLua(currentDraft());
  runAudit();
});

document.querySelector('#audit-lua-btn')!.addEventListener('click', runAudit);

document.querySelector('#export-sfpack-btn')!.addEventListener('click', async () => {
  const draft = currentDraft();
  const res = await compileSfPackArchive(draft);
  exportOutput.classList.toggle('error', res.errors.length > 0);
  if (res.errors.length > 0) {
    exportOutput.textContent = `打包未通过：${res.errors.join('；')}`;
    return;
  }
  const filename = `${draft.packId}-${draft.version}.sfpack`;
  downloadBlob(res.zipBytes, filename, 'application/zip');
  exportOutput.textContent = `已生成 ${filename}（${res.zipBytes.length} 字节，${res.fileCount} 个文件，SHA-256: ${res.archiveSha256.slice(0, 16)}…）。传到手机后在听野 App「能力商店 → 导入本地自测包」即可实测。`;
});

document.querySelector('#export-notebook-btn')!.addEventListener('click', () => {
  const draft = currentDraft();
  const nb = buildYoloxFreeGpuNotebook(draft);
  downloadBlob(nb, `${draft.packId}-train-colab-modelscope.ipynb`, 'application/x-ipynb+json');
  exportOutput.classList.remove('error');
  exportOutput.textContent = `已导出免费 GPU 训练笔记本 ${draft.packId}-train-colab-modelscope.ipynb，可上传至魔搭或 Google Colab 运行。`;
});

luaEditor.value = generateDefaultLua(currentDraft());
redrawCanvas();
runAudit();
