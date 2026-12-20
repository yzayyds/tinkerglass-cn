// A .dpf text layer, built in the browser: the overlay's ASCII cells (0x20-0x5F) rasterised from
// any font at the goggles' two cell sizes, EW-compressed exactly as the mod expects.
//
// The format (see gen_dpf.py and mods/osd_fonts/osd_fonts.c): "DPF1", u16 version, u16 sheet count,
// then per sheet a 64-byte header {char name[32]; u16 cell_w, cell_h, frame_w, frame_h, cols,
// rows; u32 data_off; 16 bytes pad} and the sheets' streams. A text layer is sparse: two sheets
// (the BF ones, which the loader also uses for the INAV canvas), four rows of cells.

export const TEXT_LO = 0x20;
export const TEXT_HI = 0x5f;

/** The two sheets a text layer needs: name, cell size, baseline row (measured on DJI's sheets). */
export const SHEETS = [
  { name: "MxDisplayPortBFHDFont", cw: 36, ch: 54, baseline: 42, cap: 32 },
  { name: "MxDisplayPortBFAutoFont", cw: 44, ch: 66, baseline: 51, cap: 39 },
] as const;

/** GIF-style LZW, the encoding EwDecompress expects: 9..12-bit codes, LSB first over 32-bit
 *  little-endian words, CLEAR 0x100, END 0x101. Widths follow the *decoder's* table schedule. */
export function lzwEncode(src: Uint8Array): Uint8Array {
  const words: number[] = [];
  let bits = 0, nbits = 0;
  let width = 9, decFree = 0x102, prevEmitted = false;
  const table = new Map<number, number>();   // key = (code << 8) | byte
  let nxt = 0x102, cur = -1;

  // JavaScript numbers are good to 2^53, and shifts truncate at 32 bits, so the accumulator
  // is kept as a plain number and drained 32 bits at a time (it never holds more than 44)
  const emit = (code: number) => {
    bits += code * 2 ** nbits;
    nbits += width;
    while (nbits >= 32) {
      words.push(bits % 2 ** 32 >>> 0);
      bits = Math.floor(bits / 2 ** 32);
      nbits -= 32;
    }
    if (prevEmitted && decFree < 4096) {
      decFree++;
      if (decFree === 1 << width && width < 12) width++;
    }
    prevEmitted = true;
  };
  const clear = () => {
    emit(0x100);
    table.clear();
    nxt = 0x102;
    width = 9;
    decFree = 0x102;
    prevEmitted = false;
  };

  clear();
  for (const byte of src) {
    if (cur < 0) { cur = byte; continue; }
    const key = (cur << 8) | byte;
    const hit = table.get(key);
    if (hit !== undefined) { cur = hit; continue; }
    emit(cur);
    if (nxt < 4096) table.set(key, nxt++);
    else clear();
    cur = byte;
  }
  if (cur >= 0) emit(cur);
  emit(0x101);
  if (nbits > 0) words.push(bits % 2 ** 32 >>> 0);   // pad out the last word
  const out = new Uint8Array(words.length * 4);
  const dv = new DataView(out.buffer);
  words.forEach((w, i) => dv.setUint32(i * 4, w >>> 0, true));
  return out;
}

/** One sheet's pixels: RGBA, white ink, coverage in alpha - what the engine premultiplies. */
export function sheetPixels(name: string, draw: (ctx: CanvasRenderingContext2D, sheet: typeof SHEETS[number]) => void): { name: string; cw: number; ch: number; w: number; h: number; rows: number; rgba: Uint8Array } {
  const sheet = SHEETS.find((s) => s.name === name)!;
  const w = sheet.cw * 16, h = sheet.ch * 4;
  const canvas = document.createElement("canvas");
  canvas.width = w;
  canvas.height = h;
  const ctx = canvas.getContext("2d", { willReadFrequently: true })!;
  ctx.clearRect(0, 0, w, h);
  ctx.fillStyle = "#fff";
  draw(ctx, sheet);
  return { name, cw: sheet.cw, ch: sheet.ch, w, h, rows: 4, rgba: new Uint8Array(ctx.getImageData(0, 0, w, h).data) };
}

/** Assemble the .dpf bytes for a list of rendered sheets. */
export function buildDpf(sheets: ReturnType<typeof sheetPixels>[]): Uint8Array {
  const head = new Uint8Array(8 + 64 * sheets.length);
  head.set([0x44, 0x50, 0x46, 0x31], 0);          // "DPF1"
  const hv = new DataView(head.buffer);
  hv.setUint16(4, 1, true);                        // version
  hv.setUint16(6, sheets.length, true);
  let off = head.length;
  const streams: Uint8Array[] = [];
  sheets.forEach((s, i) => {
    const h = 8 + 64 * i;
    const name = new TextEncoder().encode(s.name);
    head.set(name.subarray(0, 31), h);
    hv.setUint16(h + 32, s.cw, true);
    hv.setUint16(h + 34, s.ch, true);
    hv.setUint16(h + 36, s.w, true);
    hv.setUint16(h + 38, s.h, true);
    hv.setUint16(h + 40, 16, true);
    hv.setUint16(h + 42, s.rows, true);
    hv.setUint32(h + 44, off, true);
    const px = new Uint8Array(s.rgba.length);       // straight alpha, white ink
    for (let j = 0; j < s.rgba.length; j += 4) {
      px[j] = 255; px[j + 1] = 255; px[j + 2] = 255; px[j + 3] = s.rgba[j + 3];
    }
    const stream = lzwEncode(px);
    streams.push(stream);
    off += stream.length;
  });
  const out = new Uint8Array(off);
  out.set(head, 0);
  let at = head.length;
  for (const s of streams) { out.set(s, at); at += s.length; }
  return out;
}

/** One size per sheet: DJI's cap height, shrunk until the widest glyph fits its cell. */
function sizeFor(ctx: CanvasRenderingContext2D, family: string, cw: number, cap: number): number {
  for (let px = Math.round(cap / 0.7); px > 8; px--) {
    ctx.font = `${px}px "${family}"`;
    let widest = 0;
    for (let code = 0x21; code <= 0x5f; code++) widest = Math.max(widest, ctx.measureText(String.fromCharCode(code)).width);
    if (widest <= cw - 6) return px;
  }
  return 8;
}

/** Rasterise the ASCII cells of `family` into a text layer (.dpf bytes). */
export function fontToTextLayer(family: string): Uint8Array {
  const sheets = SHEETS.map((s) => sheetPixels(s.name, (ctx, sheet) => {
    const px = sizeFor(ctx, family, sheet.cw, sheet.cap);
    ctx.font = `${px}px "${family}"`;
    ctx.textBaseline = "alphabetic";
    ctx.textAlign = "left";
    for (let code = TEXT_LO; code <= TEXT_HI; code++) {
      const ch = String.fromCharCode(code);
      const w = ctx.measureText(ch).width;
      const r = Math.floor((code - TEXT_LO) / 16), c = (code - TEXT_LO) % 16;
      ctx.fillText(ch, c * sheet.cw + Math.max(0, (sheet.cw - w) / 2), r * sheet.ch + sheet.baseline);
    }
  }));
  return buildDpf(sheets);
}

/** Load a font file into the document so canvas text can use it (both converters draw with it).
 *  Returns the family name. */
export async function loadFontFace(file: File): Promise<string> {
  const family = `osd_fonts-${Date.now().toString(36)}`;
  const face = new FontFace(family, await file.arrayBuffer());
  await face.load();
  document.fonts.add(face);
  return family;
}

/** Decode an EW stream - the exact inverse of lzwEncode, transcribed from gen_dpf.py. */
export function lzwDecode(stream: Uint8Array, expect: number): Uint8Array {
  const dv = new DataView(stream.buffer, stream.byteOffset, stream.byteLength);
  const bits = Math.floor(stream.length / 4) * 32;
  let pos = 0;
  const read = (n: number): number => {
    if (pos + n > bits) return -1;
    let v = 0;
    for (let i = 0; i < n; i++, pos++) v |= ((dv.getUint32((pos >> 5) * 4, true) >>> (pos & 31)) & 1) << i;
    return v;
  };
  const out: number[] = [];
  let table: number[][] = [], free = 0x102, width = 9, prev: number[] | null = null;
  const reset = () => {
    table = Array.from({ length: 258 }, (_, i) => (i < 256 ? [i] : []));
    free = 0x102;
    width = 9;
    prev = null;
  };
  reset();
  while (out.length < expect) {
    const c = read(width);
    if (c < 0 || c === 0x101) break;
    if (c === 0x100) { reset(); continue; }
    let entry: number[];
    if (c < free) entry = table[c];
    else if (c === free && prev) entry = [...prev, prev[0]];
    else throw new Error(`bad code ${c} (free ${free})`);
    out.push(...entry);
    if (prev && free < 4096) {
      table[free] = [...prev, entry[0]];
      free++;
      if (free === 1 << width && width < 12) width++;
    }
    prev = entry;
  }
  if (out.length !== expect) throw new Error(`decoded ${out.length} of ${expect} bytes`);
  return Uint8Array.from(out);
}

export type Sheet = {
  name: string; cw: number; ch: number; cols: number; rows: number;
  w: number; h: number; rgba: Uint8Array;
};

/** Parse a .dpf into its sheets, pixels decoded. */
export function readSheets(d: Uint8Array): Sheet[] {
  if (new TextDecoder().decode(d.subarray(0, 4)) !== "DPF1") throw new Error("not a .dpf");
  const dv = new DataView(d.buffer, d.byteOffset, d.byteLength);
  const count = dv.getUint16(6, true);
  const out: Sheet[] = [];
  for (let i = 0; i < count; i++) {
    const h = 8 + 64 * i;
    const name = new TextDecoder().decode(d.subarray(h, h + 32)).replace(/\0+$/, "");
    const cw = dv.getUint16(h + 32, true), ch = dv.getUint16(h + 34, true);
    const w = dv.getUint16(h + 36, true), hh = dv.getUint16(h + 38, true);
    const cols = dv.getUint16(h + 40, true), rows = dv.getUint16(h + 42, true);
    const off = dv.getUint32(h + 44, true);
    const end = i + 1 < count ? dv.getUint32(8 + 64 * (i + 1) + 44, true) : d.length;
    out.push({ name, cw, ch, cols, rows, w, h: hh, rgba: lzwDecode(d.subarray(off, end), w * hh * 4) });
  }
  return out;
}

/** Draw a line of codes from a sheet, 2x, the way the overlay would. */
export function drawRow(canvas: HTMLCanvasElement, sheet: Sheet, codes: number[], scale = 2): void {
  const w = sheet.cw * codes.length;
  const flat = document.createElement("canvas");
  flat.width = w;
  flat.height = sheet.ch;
  const fctx = flat.getContext("2d")!;
  const img = fctx.createImageData(w, sheet.ch);
  const first = sheet.rows === 4 ? TEXT_LO : 0;
  codes.forEach((code, i) => {
    const idx = code - first;
    const r = Math.floor(idx / 16), c = idx % 16;
    for (let y = 0; y < sheet.ch; y++) {
      for (let x = 0; x < sheet.cw; x++) {
        const src = (((r * sheet.ch + y) * sheet.w) + c * sheet.cw + x) * 4;
        const dst = (y * w + i * sheet.cw + x) * 4;
        img.data[dst] = 255; img.data[dst + 1] = 255; img.data[dst + 2] = 255;
        img.data[dst + 3] = sheet.rgba[src + 3];
      }
    }
  });
  fctx.putImageData(img, 0, 0);
  canvas.width = w * scale;
  canvas.height = sheet.ch * scale;
  const ctx = canvas.getContext("2d")!;
  ctx.fillStyle = "#101216";
  ctx.fillRect(0, 0, canvas.width, canvas.height);
  ctx.imageSmoothingEnabled = false;
  ctx.drawImage(flat, 0, 0, canvas.width, canvas.height);
}
