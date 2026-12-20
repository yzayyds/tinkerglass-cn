// A strict decoder for the JPEGs the background mod writes, written separately from the
// encoder that drew the pictures: baseline (SOF0), 8 bit, every component unsubsampled, Huffman tables
// from the file, one scan, no restart markers, nothing after EOI. Anything else throws, so a
// stream the goggles' hardware decoder might choke on fails the tests. Test-only, not fast.

export interface Jpeg {
  width: number;
  height: number;
  /** marker names in file order, e.g. ["SOI", "APP0", "DQT", …, "SOS", "EOI"] */
  markers: string[];
  /** DHT: class/id → number of symbols */
  tables: Record<string, number>;
  /** SOF0 components: id, sampling (h << 4 | v), quantisation table */
  components: { id: number; sampling: number; table: number }[];
  rgb: Uint8Array;
}

const ZZ = [
  0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
  35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47,
  55, 62, 63,
];
const NAMES: Record<number, string> = { 0xd8: "SOI", 0xe0: "APP0", 0xdb: "DQT", 0xc0: "SOF0", 0xc4: "DHT", 0xda: "SOS", 0xd9: "EOI" };

interface Huff { maxcode: Int32Array; valptr: Int32Array; mincode: Int32Array; vals: Uint8Array }

/** canonical codes from the code-length counts (T.81 Annex C, F.2.2.3) */
function huffman(bits: Uint8Array, vals: Uint8Array): Huff {
  const maxcode = new Int32Array(17).fill(-1), valptr = new Int32Array(17), mincode = new Int32Array(17);
  let code = 0, k = 0;
  for (let len = 1; len <= 16; len++) {
    valptr[len] = k;
    mincode[len] = code;
    code += bits[len - 1];
    k += bits[len - 1];
    if (code > 1 << len) throw new Error("DHT: over-full code");
    if (bits[len - 1]) maxcode[len] = code - 1;
    code <<= 1;
  }
  if (k !== vals.length) throw new Error("DHT: symbol count");
  return { maxcode, valptr, mincode, vals };
}

// cos((2x+1)uπ/16) · C(u)/2
const IDCT: number[][] = Array.from({ length: 8 }, (_, x) =>
  Array.from({ length: 8 }, (_, u) => (u ? 1 : Math.SQRT1_2) / 2 * Math.cos(((2 * x + 1) * u * Math.PI) / 16)));

function idct(c: Float64Array, out: Float64Array): void {
  const tmp = new Float64Array(64);
  for (let v = 0; v < 8; v++)
    for (let x = 0; x < 8; x++) {
      let s = 0;
      for (let u = 0; u < 8; u++) s += IDCT[x][u] * c[v * 8 + u];
      tmp[v * 8 + x] = s;
    }
  for (let y = 0; y < 8; y++)
    for (let x = 0; x < 8; x++) {
      let s = 0;
      for (let v = 0; v < 8; v++) s += IDCT[y][v] * tmp[v * 8 + x];
      out[y * 8 + x] = s;
    }
}

export function decodeJpeg(buf: Uint8Array): Jpeg {
  let p = 0;
  const u16 = (i: number) => (buf[i] << 8) | buf[i + 1];
  const fail = (m: string): never => { throw new Error(`JPEG at byte ${p}: ${m}`); };
  const markers: string[] = [];
  const tables: Record<string, number> = {};
  const quant: (Uint16Array | undefined)[] = [];
  const dc: (Huff | undefined)[] = [], ac: (Huff | undefined)[] = [];
  let width = 0, height = 0;
  let components: Jpeg["components"] = [];
  let scan: { comp: number; dc: number; ac: number }[] = [];
  let planes: Float64Array[] = [];

  if (u16(0) !== 0xffd8) fail("no SOI");
  markers.push("SOI");
  p = 2;
  for (;;) {
    if (buf[p] !== 0xff) fail("expected a marker");
    const m = buf[p + 1];
    const name = NAMES[m] ?? fail(`unexpected marker 0x${m.toString(16)}`);
    markers.push(name);
    if (m === 0xd9) { p += 2; break; }
    const len = u16(p + 2), seg = buf.subarray(p + 4, p + 2 + len);
    if (p + 2 + len > buf.length) fail("segment past the end");
    if (m === 0xe0) {
      if (String.fromCharCode(...seg.subarray(0, 5)) !== "JFIF\0") fail("APP0 is not JFIF");
    } else if (m === 0xdb) {
      for (let i = 0; i < seg.length; i += 65) {
        if (seg[i] >> 4) fail("16-bit quantisation table");
        const q = new Uint16Array(64);
        for (let k = 0; k < 64; k++) { q[ZZ[k]] = seg[i + 1 + k]; if (!q[ZZ[k]]) fail("zero in a quantisation table"); }
        quant[seg[i] & 15] = q;
      }
    } else if (m === 0xc0) {
      if (seg[0] !== 8) fail("not 8 bit");
      height = u16(p + 5);
      width = u16(p + 7);
      components = [];
      for (let i = 0; i < seg[5]; i++) components.push({ id: seg[6 + 3 * i], sampling: seg[7 + 3 * i], table: seg[8 + 3 * i] });
      if (components.some((c) => c.sampling !== 0x11)) fail("subsampled component");
    } else if (m === 0xc4) {
      for (let i = 0; i < seg.length;) {
        const tc = seg[i], bits = seg.subarray(i + 1, i + 17);
        const n = bits.reduce((a, b) => a + b, 0);
        const h = huffman(bits, seg.subarray(i + 17, i + 17 + n));
        tables[tc.toString(16).padStart(2, "0")] = n;
        (tc >> 4 ? ac : dc)[tc & 15] = h;
        i += 17 + n;
      }
    } else if (m === 0xda) {
      scan = [];
      for (let i = 0; i < seg[0]; i++) {
        const comp = components.findIndex((c) => c.id === seg[1 + 2 * i]);
        if (comp < 0) fail("scan names an unknown component");
        scan.push({ comp, dc: seg[2 + 2 * i] >> 4, ac: seg[2 + 2 * i] & 15 });
      }
      const s = 1 + 2 * seg[0];
      if (seg[s] !== 0 || seg[s + 1] !== 63 || seg[s + 2] !== 0) fail("not a sequential scan");
      if (scan.length !== components.length) fail("not one interleaved scan");
      p = p + 2 + len;
      p = decodeScan(p);
      continue;
    }
    p += 2 + len;
  }
  if (p !== buf.length) fail("bytes after EOI");
  return { width, height, markers, tables, components, rgb: toRgb() };

  // ---- the scan ----
  function decodeScan(start: number): number {
    let q = start, acc = 0, n = 0;
    const bit = (): number => {
      if (!n) {
        if (q >= buf.length) fail("scan runs past the end");
        let b = buf[q++];
        if (b === 0xff) {
          if (buf[q] !== 0) fail(`marker 0x${buf[q].toString(16)} inside the scan`);
          q++;
        }
        acc = b;
        n = 8;
      }
      n--;
      return (acc >> n) & 1;
    };
    const receive = (s: number) => { let v = 0; for (let i = 0; i < s; i++) v = (v << 1) | bit(); return v; };
    const extend = (v: number, s: number) => (s && v < 1 << (s - 1) ? v - (1 << s) + 1 : v);
    const symbol = (h: Huff) => {
      let code = bit();
      for (let len = 1; len <= 16; len++) {
        if (h.maxcode[len] >= 0 && code <= h.maxcode[len]) return h.vals[h.valptr[len] + code - h.mincode[len]];
        code = (code << 1) | bit();
      }
      return fail("bad Huffman code");
    };
    const bw = Math.ceil(width / 8), bh = Math.ceil(height / 8);
    planes = components.map(() => new Float64Array(bw * 8 * bh * 8));
    const pred = components.map(() => 0);
    const coef = new Float64Array(64), px = new Float64Array(64);
    for (let by = 0; by < bh; by++)
      for (let bx = 0; bx < bw; bx++)
        for (const sc of scan) {
          const c = components[sc.comp], qt = quant[c.table] ?? fail("missing quantisation table");
          const hd = dc[sc.dc] ?? fail("missing DC table"), ha = ac[sc.ac] ?? fail("missing AC table");
          coef.fill(0);
          const t = symbol(hd);
          if (t > 11) fail("DC category > 11");
          pred[sc.comp] += extend(receive(t), t);
          coef[0] = pred[sc.comp] * qt[0];
          for (let k = 1; k < 64;) {
            const rs = symbol(ha), r = rs >> 4, s = rs & 15;
            if (!s) {
              if (r === 15) { k += 16; continue; }
              if (r) fail("bad AC symbol");
              break;   // EOB
            }
            k += r;
            if (k > 63) fail("AC run past the block");
            if (s > 10) fail("AC category > 10");
            coef[ZZ[k]] = extend(receive(s), s) * qt[ZZ[k]];
            k++;
          }
          idct(coef, px);
          const plane = planes[sc.comp];
          for (let y = 0; y < 8; y++)
            for (let x = 0; x < 8; x++) plane[(by * 8 + y) * bw * 8 + bx * 8 + x] = px[y * 8 + x] + 128;
        }
    if (n && (acc & ((1 << n) - 1)) !== (1 << n) - 1) fail("padding bits are not 1s");
    return q;
  }

  function toRgb(): Uint8Array {
    const out = new Uint8Array(width * height * 3), stride = Math.ceil(width / 8) * 8;
    const clamp = (v: number) => Math.max(0, Math.min(255, Math.round(v)));
    for (let y = 0; y < height; y++)
      for (let x = 0; x < width; x++) {
        const i = y * stride + x, Y = planes[0][i], cb = planes[1][i] - 128, cr = planes[2][i] - 128;
        const o = (y * width + x) * 3;
        out[o] = clamp(Y + 1.402 * cr);
        out[o + 1] = clamp(Y - 0.344136 * cb - 0.714136 * cr);
        out[o + 2] = clamp(Y + 1.772 * cb);
      }
    return out;
  }
}
