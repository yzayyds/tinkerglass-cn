// An .ofa atlas for the goggles' own OSD text, built in the browser from any font: the four stock
// OSD faces rasterised at DJI's cap heights, as gen_ofa.py --ttf does (the format is described in
// ../ofa.h). The font file is loaded with dpf.ts' loadFontFace.

/** The four faces, in file order: DuFontOSDFontSize22/26/32/38, their ascent and the ink height
 *  of 'T' in DJI's own face, which ours is sized to match. */
export const FACES = [
  { ascent: 20, cap: 13 },
  { ascent: 25, cap: 16 },
  { ascent: 31, cap: 22 },
  { ascent: 33, cap: 22 },
] as const;

/** What a converted font serves: printable ASCII and the few extras the OSD shows. Anything else
 *  keeps DJI's glyph. */
export const CHARS = [
  ...Array.from({ length: 127 - 32 }, (_, i) => String.fromCharCode(32 + i)),
  "°", "µ", "±", "×", "÷", "…", "·", "–", "—", "ä", "ö", "ü", "ß", "é",
];

export interface Glyph {
  code: number;
  ox: number;           // ink box relative to the pen on the baseline
  oy: number;
  w: number;
  h: number;
  advance: number;
  coverage: Uint8Array; // w * h, row-major
}

export interface Face {
  ascent: number;
  descent: number;
  glyphs: Glyph[];
}

/** Assemble the .ofa bytes; glyphs are written sorted by code (the mod's lookup is a binary search). */
export function buildOfa(faces: Face[]): Uint8Array {
  if (faces.length !== FACES.length) throw new Error(`an atlas has ${FACES.length} faces`);
  const sorted = faces.map((f) => ({ ...f, glyphs: [...f.glyphs].sort((a, b) => a.code - b.code) }));
  const head = 8 + 16 * faces.length;
  const size = sorted.reduce((n, f) => n + f.glyphs.reduce((m, g) => m + 16 + g.w * g.h, 0), head);
  const out = new Uint8Array(size);
  const dv = new DataView(out.buffer);
  out.set([0x4f, 0x46, 0x41, 0x31], 0);   // "OFA1"
  dv.setUint16(4, 1, true);
  dv.setUint16(6, faces.length, true);
  let at = head;
  sorted.forEach((f, i) => {
    const recOff = at, blobOff = recOff + 16 * f.glyphs.length;
    const h = 8 + 16 * i;
    dv.setUint16(h, f.ascent, true);
    dv.setUint16(h + 2, f.descent, true);
    dv.setUint16(h + 4, f.glyphs.length, true);
    dv.setUint32(h + 8, recOff, true);
    dv.setUint32(h + 12, blobOff, true);
    let blob = 0;
    f.glyphs.forEach((g, k) => {
      if (g.w > 255 || g.h > 255 || g.advance > 255 || g.coverage.length !== g.w * g.h) throw new Error(`glyph ${g.code} does not fit an atlas record`);
      const r = recOff + 16 * k;
      dv.setUint16(r, g.code, true);
      dv.setInt16(r + 2, g.ox, true);
      dv.setInt16(r + 4, g.oy, true);
      out[r + 6] = g.w;
      out[r + 7] = g.h;
      out[r + 8] = Math.max(0, g.advance);
      dv.setUint32(r + 12, blob, true);
      out.set(g.coverage, blobOff + blob);
      blob += g.coverage.length;
    });
    at = blobOff + blob;
  });
  return out;
}

/** The number of glyphs per face of an .ofa file, or null if it is not one (a quick check
 *  before an upload; the mod checks every record itself). */
export function ofaGlyphs(bytes: Uint8Array): number[] | null {
  if (bytes.length < 8 + 16 * FACES.length || String.fromCharCode(...bytes.subarray(0, 4)) !== "OFA1") return null;
  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (dv.getUint16(4, true) !== 1 || dv.getUint16(6, true) !== FACES.length) return null;
  return FACES.map((_, i) => dv.getUint16(8 + 16 * i + 4, true));
}

/** Rasterise `family` into the four faces: the pixel size whose 'T' is as tall as DJI's, then
 *  every character's ink box and 8-bit coverage. */
export function fontToFaces(family: string): Face[] {
  const canvas = document.createElement("canvas");
  const ctx = canvas.getContext("2d", { willReadFrequently: true })!;
  return FACES.map(({ ascent, cap }) => {
    let px = 8;
    for (; px < 80; px++) {
      ctx.font = `${px}px "${family}"`;
      const m = ctx.measureText("T");
      if (Math.round(m.actualBoundingBoxAscent + m.actualBoundingBoxDescent) >= cap) break;
    }
    const W = px * 4, H = px * 3, penX = px, base = px * 2;
    canvas.width = W;
    canvas.height = H;
    ctx.font = `${px}px "${family}"`;
    ctx.textBaseline = "alphabetic";
    ctx.textAlign = "left";
    ctx.fillStyle = "#fff";
    const glyphs: Glyph[] = [];
    for (const ch of CHARS) {
      ctx.clearRect(0, 0, W, H);
      ctx.fillText(ch, penX, base);
      const a = ctx.getImageData(0, 0, W, H).data;
      let x0 = W, y0 = H, x1 = -1, y1 = -1;
      for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) {
        if (!a[(y * W + x) * 4 + 3]) continue;
        if (x < x0) x0 = x;
        if (x > x1) x1 = x;
        if (y < y0) y0 = y;
        if (y > y1) y1 = y;
      }
      if (x1 < 0) continue;                        // no ink (space): DJI's glyph stays
      const w = x1 - x0 + 1, h = y1 - y0 + 1;
      if (w > 255 || h > 255) continue;
      const coverage = new Uint8Array(w * h);
      for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) coverage[y * w + x] = a[((y0 + y) * W + x0 + x) * 4 + 3];
      glyphs.push({ code: ch.charCodeAt(0), ox: x0 - penX, oy: y0 - base, w, h, advance: Math.round(ctx.measureText(ch).width), coverage });
    }
    return { ascent, descent: ascent - 6, glyphs };
  });
}

/** Draw `text` from face `face` of an .ofa file, white on the canvas's own background, at the
 *  atlas's own advances (on the goggles DJI's advances are kept; this is only a look at the shapes). */
export function drawSample(canvas: HTMLCanvasElement, bytes: Uint8Array, face: number, text: string): void {
  if (!ofaGlyphs(bytes)) throw new Error("not an .ofa atlas");
  const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const h = 8 + 16 * face;
  const ascent = dv.getUint16(h, true), count = dv.getUint16(h + 4, true);
  const recOff = dv.getUint32(h + 8, true), blobOff = dv.getUint32(h + 12, true);
  const glyphs = new Map<number, { ox: number; oy: number; w: number; h: number; adv: number; off: number }>();
  for (let k = 0; k < count; k++) {
    const r = recOff + 16 * k;
    glyphs.set(dv.getUint16(r, true), {
      ox: dv.getInt16(r + 2, true), oy: dv.getInt16(r + 4, true), w: bytes[r + 6], h: bytes[r + 7], adv: bytes[r + 8], off: dv.getUint32(r + 12, true),
    });
  }
  const space = Math.round(ascent / 3);
  const pad = 8, lineH = Math.round(ascent * 1.5);
  const width = [...text].reduce((n, ch) => n + (glyphs.get(ch.charCodeAt(0))?.adv || space), 0) + pad * 2;
  canvas.width = width;
  canvas.height = lineH + pad;
  const ctx = canvas.getContext("2d")!;
  ctx.fillStyle = "#101216";
  ctx.fillRect(0, 0, canvas.width, canvas.height);
  let x = pad;
  const base = pad + ascent;
  for (const ch of text) {
    const g = glyphs.get(ch.charCodeAt(0));
    if (!g) { x += space; continue; }
    if (g.w && g.h) {
      const img = ctx.createImageData(g.w, g.h);
      for (let i = 0; i < g.w * g.h; i++) {
        img.data.set([255, 255, 255, bytes[blobOff + g.off + i] ?? 0], i * 4);
      }
      // putImageData replaces pixels; draw through a scratch canvas so the coverage blends
      const tile = document.createElement("canvas");
      tile.width = g.w;
      tile.height = g.h;
      tile.getContext("2d")!.putImageData(img, 0, 0);
      ctx.drawImage(tile, x + g.ox, base + g.oy);
    }
    x += g.adv || space;
  }
}
