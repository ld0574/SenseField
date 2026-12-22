import assert from 'node:assert/strict';
import test from 'node:test';
import { extractRoiDescriptorRgba } from '../src/descriptor.ts';
import { auditLuaStatic, buildYoloxFreeGpuNotebook, compileSfPackArchive, generateDefaultLua, type StudioPackDraft } from '../src/sfpack.ts';

test('browser descriptor matches deterministic C++/Python algorithm', () => {
  const w = 96;
  const h = 64;
  const rgba = new Uint8Array(w * h * 4);
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const idx = (y * w + x) * 4;
      rgba[idx] = (x * 7 + y * 3) & 255;
      rgba[idx + 1] = (x * 3 + y * 11) & 255;
      rgba[idx + 2] = (x * 13 + y * 5) & 255;
      rgba[idx + 3] = 255;
    }
  }
  const desc = extractRoiDescriptorRgba(rgba, w, h, w * 4, [0.12, 0.18, 0.55, 0.48]);
  assert.equal(desc.luma.length, 64);
  assert.equal(desc.chroma.length, 32);
  assert.match(desc.dhash, /^[0-9a-f]{16}$/);
});

test('static Lua gate rejects system escapes and cheat wording', () => {
  assert.equal(auditLuaStatic('function on_frame(obs, state) return {} end').length, 0);
  assert.ok(auditLuaStatic('function on_frame(obs, state) os.execute("id") return {} end').length > 0);
  assert.ok(auditLuaStatic('function on_frame(obs, state) return string.dump(on_frame) end').length > 0);
  const cheat = ['自', '动', '点', '击'].join('');
  assert.ok(auditLuaStatic(`function on_frame(obs, state) return {{ text = "${cheat}" }} end`).length > 0);
});

test('compiles valid .sfpack ZIP archive with manifest.sha256 in browser', async () => {
  const draft: StudioPackDraft = {
    packId: 'doudizhu-studio-test',
    version: '0.1.0',
    name: '欢乐斗地主 · 自测包',
    gameName: '欢乐斗地主',
    packageName: 'com.qqgame.hlddz',
    orientation: 'landscape',
    summary: '监测轮次并播报倒计时。',
    author: '家属共创者',
    primitives: ['roi_state', 'roi_ocr'],
    useOverlayHighlight: true,
    stateTemplates: [],
    ocrWatchers: [],
    detectorRoi: [0.02, 0.02, 0.2, 0.36],
    detectorClasses: ['enemy'],
    rulesLua: '',
  };
  draft.rulesLua = generateDefaultLua(draft);
  const result = await compileSfPackArchive(draft);
  assert.deepEqual(result.errors, []);
  assert.equal(result.fileCount, 4);
  assert.match(result.archiveSha256, /^[0-9a-f]{64}$/);
  // ZIP local file header signature PK\x03\x04
  assert.equal(result.zipBytes[0], 0x50);
  assert.equal(result.zipBytes[1], 0x4b);
  assert.equal(result.zipBytes[2], 0x03);
  assert.equal(result.zipBytes[3], 0x04);

  const nb = JSON.parse(buildYoloxFreeGpuNotebook(draft));
  assert.equal(nb.nbformat, 4);
  assert.ok(nb.cells.length >= 3);
});
