/**
 * Exact browser-local counterpart of native C++ sf_extract_roi_descriptor and
 * Python extract_roi_descriptor_rgba. Compiles 8x8 zero-mean luma, 4x4 CbCr
 * chroma, and 64-bit dHash directly from Canvas RGBA pixels without uploading
 * player screenshots to any server.
 */

export type NormalizedRect = [number, number, number, number];

export interface RoiDescriptor {
  dhash: string;
  luma: number[];
  chroma: number[];
  active_mask: string;
}

function clampInt(val: number, lo: number, hi: number): number {
  return val < lo ? lo : val > hi ? hi : val;
}

function pixelLuma(r: number, g: number, b: number): number {
  return (77 * r + 150 * g + 29 * b) >> 8;
}

function sampleRgba(
  rgba: Uint8Array | Uint8ClampedArray,
  width: number,
  height: number,
  rowStride: number,
  roi: NormalizedRect,
  gx: number,
  gy: number,
  gridW: number,
  gridH: number,
): [number, number, number] {
  const [rx, ry, rw, rh] = roi;
  const x0 = clampInt(Math.floor(rx * width), 0, width - 1);
  const y0 = clampInt(Math.floor(ry * height), 0, height - 1);
  const x1 = clampInt(Math.ceil((rx + rw) * width), x0 + 1, width);
  const y1 = clampInt(Math.ceil((ry + rh) * height), y0 + 1, height);
  const x = clampInt(x0 + Math.trunc(((2 * gx + 1) * (x1 - x0)) / (2 * gridW)), x0, x1 - 1);
  const y = clampInt(y0 + Math.trunc(((2 * gy + 1) * (y1 - y0)) / (2 * gridH)), y0, y1 - 1);
  const idx = y * rowStride + x * 4;
  return [rgba[idx], rgba[idx + 1], rgba[idx + 2]];
}

export function extractRoiDescriptorRgba(
  rgba: Uint8Array | Uint8ClampedArray,
  width: number,
  height: number,
  rowStride: number,
  roi: NormalizedRect,
): RoiDescriptor {
  if (width <= 0 || height <= 0 || rowStride < width * 4) {
    throw new Error('Invalid image dimensions or row stride');
  }
  const rawLuma: number[] = [];
  let sum = 0;
  for (let y = 0; y < 8; y++) {
    for (let x = 0; x < 8; x++) {
      const [r, g, b] = sampleRgba(rgba, width, height, rowStride, roi, x, y, 8, 8);
      const l = pixelLuma(r, g, b);
      rawLuma.push(l);
      sum += l;
    }
  }
  const mean = Math.trunc(sum / 64);
  const luma = rawLuma.map((v) => clampInt(v - mean + 128, 0, 255));

  let dhash = 0n;
  for (let y = 0; y < 8; y++) {
    for (let x = 0; x < 8; x++) {
      const [lr, lg, lb] = sampleRgba(rgba, width, height, rowStride, roi, x, y, 9, 8);
      const [rr, rg, rb] = sampleRgba(rgba, width, height, rowStride, roi, x + 1, y, 9, 8);
      if (pixelLuma(lr, lg, lb) < pixelLuma(rr, rg, rb)) {
        dhash |= 1n << BigInt(y * 8 + x);
      }
    }
  }

  const chroma: number[] = [];
  for (let y = 0; y < 4; y++) {
    for (let x = 0; x < 4; x++) {
      const [r, g, b] = sampleRgba(rgba, width, height, rowStride, roi, x, y, 4, 4);
      const cb = clampInt(128 + ((-43 * r - 85 * g + 128 * b) >> 8), 0, 255);
      const cr = clampInt(128 + ((128 * r - 107 * g - 21 * b) >> 8), 0, 255);
      chroma.push(cb, cr);
    }
  }

  return {
    dhash: dhash.toString(16).padStart(16, '0'),
    luma,
    chroma,
    active_mask: '0000000000000000',
  };
}
