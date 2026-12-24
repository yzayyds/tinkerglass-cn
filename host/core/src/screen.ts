// Screenshots. `screenshot`: the goggles' UI alone (the GUI plane that dji_glasses draws, not
// the video plane), through core.display: write the scale into run/display/
// screencap.req, the module answers with run/display/screencap.bgra
// (BGRA, 1920x1080 divided by the scale). Needs a running session.
// `panelShot` (below): what the panel really shows, video included.
import { device, devPath } from "./contract.ts";
import { shq, sleep, type Device } from "./device.ts";

export interface Shot {
  w: number;
  h: number;
  /** RGBA, row-major */
  rgba: Uint8Array;
  scale: number;
  /** what the picture may lack compared with the panel (planes blended here) */
  notes?: string[];
}

export const SCALES = device.limits.screencap_scales;

/** Take one screenshot. `opaque` (default) sets alpha to 255: the UI is
 *  composited over the video, and transparent parts are dark in practice. */
export async function screenshot(dev: Device, opts: { scale?: number; opaque?: boolean; timeoutMs?: number } = {}): Promise<Shot> {
  const want = SCALES.includes(opts.scale ?? 1) ? (opts.scale ?? 1) : 1;
  const req = devPath("run", device.files.screencap_req), cap = devPath("run", device.files.screencap);
  const err = `${cap}.err`;
  await dev.sh(`rm -f ${shq(cap)} ${shq(err)}; echo ${want} > ${shq(req)}`);
  const end = Date.now() + (opts.timeoutMs ?? 5000);
  let ready = false;
  while (!ready && Date.now() < end) {
    await sleep(120);
    // core.display answers with the picture, or with why there is none (an older one: nothing)
    const r = await dev.sh(`if [ -f ${shq(cap)} ]; then echo ok; elif [ -f ${shq(err)} ]; then cat ${shq(err)}; fi`);
    if (r.out.trim() === "ok") ready = true;
    else if (r.out.trim()) throw new Error(`no screenshot: ${r.out.trim()}`);
  }
  if (!ready) throw new Error("no screenshot: is a session running with core.display? (status, logs)");
  const bgra = await dev.pull(cap);
  // an older core.display ignores the scale: accept any of the known sizes
  const { w: W, h: H } = device.screen;
  const scale = SCALES.find((s) => bgra.length === (W / s) * (H / s) * 4);
  if (!scale) throw new Error(`screenshot has an unexpected size (${bgra.length} bytes)`);
  const rgba = bgra;
  for (let i = 0; i < rgba.length; i += 4) {
    const b = rgba[i];
    rgba[i] = rgba[i + 2];
    rgba[i + 2] = b;
    if (opts.opaque !== false) rgba[i + 3] = 255;
  }
  return { w: W / scale, h: H / scale, rgba, scale };
}

// ---- the panel: what the display really shows ---------------------------------------------
//
// The UI canvas above is one layer of several: the FPV video, the front cameras and an app's
// picture are layers of their own. The display controller (VOP 0) blends them and, in the stock
// 1080p mode, also writes the finished picture back to memory for dji_media_server (its "plane"
// 7, `wrb`). The panel shot is that picture, read from /dev/mem (the root ADB shell may, also
// under enforcing). Read-only.
//
// Where the write-back is off (the 720p camera mode), the layers are blended here instead, from
// the VOP's register state (/proc/display/regcfg: per plane the read address, stride, crop,
// offset, alpha, and the YUV→RGB matrix) and the buffers those registers point at. `notes` says
// so, and names what that blend cannot reproduce (dimming, peaking, zebra, false colour,
// clipping, other blend algorithms).

/** Frames the write-back has buffers for: it writes them in turn, 30 to 50 a second, so a finished
 *  one stays untouched while the next RING - 1 are written. */
const RING = 5;
const BLOCK = 65536;   // the fastest to copy; the picture starts somewhere in the first one
/** A file of its own per shot, so that two at once do not take each other's. */
const shotFile = (dir: string) => `${dir}/tg-panel-${crypto.randomUUID()}.raw`;
const OUTPUT_DIR = "/tmp";   // RAM: on flash the copy can stall for longer than a round

/** Copy one finished write-back frame to `file` and print its line of /proc/display/plane, or
 *  why there is none. The driver shows the buffer only while it is written, with a frame count:
 *  the count moving on means finished, and moving less than RING until the copy is done means
 *  not overwritten meanwhile. Polls with shell builtins and at a high priority: with the CPU busy
 *  every process start costs a frame or two. */
const outputScript = (file: string) => `renice -n -20 -p $$ >/dev/null 2>&1
s() { o=; a=; while read -r x y; do
  case "$x $y" in "plane 7"*) o=1;; "VOP 1"*) break;; esac
  [ "$o" ] || continue
  case "$x $y" in *"user disabled"*) echo off; exit;; *"phy: 0x"*) f=$y; a=\${y##*phy: };; "frame cnt: "*) c=\${y#cnt: }; c=\${c%%,*}; break;; esac
done </proc/display/plane; }
n=0; c=0
while [ $n -lt 300 ]; do
  s; n=$((n+1)); [ "$a" ] || continue
  A=$((a)); C=$c; F=$f; w=\${f#*res: }; h=\${w#*x}; w=\${w%%x*}; h=\${h%%,*}
  while [ "$c" = "$C" ] && [ $n -lt 300 ]; do s; n=$((n+1)); done
  [ "$c" = "$C" ] && break
  dd if=/dev/mem bs=${BLOCK} skip=$((A/${BLOCK})) count=$(((A%${BLOCK}+w*h*4+${BLOCK}-1)/${BLOCK})) of=${file} 2>/dev/null || { echo nocopy; exit; }
  s; d=$((c-C)); [ $d -gt 0 ] && [ $d -lt ${RING} ] && { echo "$F"; exit; }
  n=$((n+15))
done
echo none`;

/** The VOP's finished picture (RGBA), or why it cannot be had. */
async function readOutput(dev: Device): Promise<{ w: number; h: number; rgba: Uint8Array } | string> {
  const file = shotFile(OUTPUT_DIR);
  try {
    const line = (await dev.sh(outputScript(file))).out.trim();
    if (line === "off") return "the display does not write its output back in this mode";
    if (line === "nocopy") return `the display's output could not be copied to ${OUTPUT_DIR}`;
    const m = /res: (\d+)x(\d+), fmt: ([\w-]+).*phy: (0x[0-9a-f]+)/.exec(line);
    if (!m) return "no finished frame of the display's output could be read";
    if (m[3] !== "rgb888-i32") return `the display's output has the format ${m[3]}`;
    const w = Number(m[1]), h = Number(m[2]), blocks = await dev.pull(file).catch(() => null);
    if (!blocks) return "the copy of the display's output could not be read";
    const px = blocks.subarray(Number(m[4]) % BLOCK);
    if (px.length < w * h * 4) return "short read of the display's output";
    const rgba = new Uint8Array(w * h * 4);
    for (let i = 0; i < rgba.length; i += 4) {   // B G R x in memory
      rgba[i] = px[i + 2]; rgba[i + 1] = px[i + 1]; rgba[i + 2] = px[i]; rgba[i + 3] = 255;
    }
    return { w, h, rgba };
  } finally { await dev.sh(`rm -f ${file}`); }
}

/** One VOP's registers from /proc/display/regcfg (`"name" : 12 ,` or `"name" : [ 1,2] ,`). */
export type Regs = Map<string, number[]>;

export function parseRegcfg(text: string, vop = 0): Regs {
  const parts = text.split(/^=+\s*vop_id:\s*(\d+)\s*=+\s*$/m);
  let body = "";
  for (let i = 1; i < parts.length; i += 2) if (Number(parts[i]) === vop) body = parts[i + 1];
  const regs: Regs = new Map();
  for (const m of body.matchAll(/"([^"]+)"\s*:\s*(\[[^\]]*\]|-?\d+)/g))
    regs.set(m[1], m[2].replace(/[[\]]/g, "").split(",").map((v) => Number(v.trim())));
  return regs;
}

export interface PanelPlane {
  id: number;
  name: string;
  /** nv12: Y plane + interleaved UV plane; bgra: premultiplied; bgrx: opaque */
  fmt: "nv12" | "bgra" | "bgrx";
  w: number;
  h: number;
  /** physical addresses and row strides in bytes */
  y: number;
  stride: number;
  uv?: number;
  uvStride?: number;
  crop: { x: number; y: number; w: number; h: number };
  pos: { x: number; y: number };
  order: number;
  /** 0–255 for a global alpha; "pixel" for per-pixel (premultiplied) alpha */
  alpha: number | "pixel";
}

export interface PanelLayout {
  w: number;
  h: number;
  /** enabled planes, bottom first */
  planes: PanelPlane[];
  /** YUV→RGB: 3x3 matrix (row-major, ×1/1024) and the Y and chroma input offsets */
  csc: { m: number[]; y0: number; c0: number };
  /** what the blend here cannot reproduce */
  notes: string[];
}

const FMT: Record<string, PanelPlane["fmt"]> = { "yuv420sp-8": "nv12", argb8888: "bgra", xrgb8888: "bgrx" };
/** register prefix and array index per plane id */
const REG_OF: Record<number, [string, number]> = { 4: ["video_", 0], 5: ["gfx_", 0], 6: ["gfx_", 1] };
/** BT.709 limited range, what the VOP is programmed with in every mode seen so far */
const CSC_709 = { m: [1192, 0, 1836, 1192, -218, -546, 1192, 2163, 0], y0: 16, c0: 128 };
const signed13 = (v: number) => (v >= 4096 ? v - 8192 : v);

/** VOP 0's planes from its registers (regcfg) and which planes are enabled in which order
 *  (/proc/display/plane, the driver's view). A plane that lost its place to another one is still
 *  enabled there; only /proc/display/status has it at order -1, not on the panel. */
export function parsePanelLayout(regcfg: string, plane: string, status = ""): PanelLayout {
  const r = parseRegcfg(regcfg, 0);
  const reg = (name: string, i = 0) => r.get(name)?.[i];
  const W = reg("frame_fmt0_hactive"), H = reg("frame_fmt0_vactive");
  if (!W || !H) throw new Error("no panel shot: /proc/display/regcfg has no VOP 0 frame size");
  const notes: string[] = [];
  const planes: PanelPlane[] = [];
  const ofVop0 = (text: string) => text.split(/^VOP 1\b/m)[0].split(/^VOP 0\b/m)[1] ?? "";
  const vop0 = ofVop0(plane);
  const unplaced = new Set([...ofVop0(status).matchAll(/plane (\d+) -\s*\w+: order\s+-1\b/g)].map((m) => Number(m[1])));
  for (const block of vop0.split(/^\s*plane /m).slice(1)) {
    const head = /^(\d+)\s*-\s*(\w+)/.exec(block);
    if (!head || !/actually enabled/.test(block)) continue;
    const id = Number(head[1]), map = REG_OF[id];
    if (!map) continue;                                   // not a plane we can read (the write-back, 7)
    if (unplaced.has(id)) { notes.push(`plane ${id} (${head[2]}) is not on the panel: another plane has its place`); continue; }
    const fmtName = /fmt:\s*([\w-]+)/.exec(block)?.[1] ?? "?";
    const fmt = FMT[fmtName];
    if (!fmt) { notes.push(`plane ${id} (${head[2]}) left out: format ${fmtName} not supported`); continue; }
    const [p, i] = map;
    const w = reg(`${p}res_hsize`, i), h = reg(`${p}res_vsize`, i), y = reg(`${p}rd_y_y_addr_addr`, i), stride = reg(`${p}y_stride_stride`, i);
    if (!w || !h || !y || !stride) { notes.push(`plane ${id} (${head[2]}) left out: no registers`); continue; }
    const crop = reg(`${p}crop_en`, i)
      ? { x: reg(`${p}crop_hoffset`, i) ?? 0, y: reg(`${p}crop_voffset`, i) ?? 0, w: reg(`${p}crop_size_h`, i) ?? w, h: reg(`${p}crop_size_v`, i) ?? h }
      : { x: 0, y: 0, w, h };
    const algSel = reg(`${p}alg_alg_sel`, i) ?? 0;
    if (algSel) notes.push(`plane ${id} (${head[2]}) blend algorithm ${algSel} drawn as normal alpha`);
    planes.push({
      id, name: head[2], fmt, w, h, y: y * 16, stride,
      ...(fmt === "nv12" ? { uv: (reg(`${p}rd_u_u_addr_addr`, i) ?? 0) * 16, uvStride: reg(`${p}uv_stride_stride`, i) ?? stride } : {}),
      crop, pos: { x: reg(`${p}offset_hoffset`, i) ?? 0, y: reg(`${p}offset_voffset`, i) ?? 0 },
      order: Number(/order:\s*(\d+)/.exec(block)?.[1] ?? 0),
      alpha: reg(`${p}alg_global_alpha_en`, i) ? Math.min(255, reg(`${p}alg_alpha`, i) ?? 255) : "pixel",
    });
  }
  planes.sort((a, b) => a.order - b.order);
  for (const [flag, what] of [["video_alg_dm_en", "dimming"], ["peaking_ctrl_en", "peaking"], ["zebra_ctrl_en", "zebra"], ["fcolor_ctrl_en", "false colour"], ["clip_dp_ctrl_en", "output clipping/gamma"]] as const)
    if (reg(flag)) notes.push(`${what} is on in the display and not drawn`);
  const m = Array.from({ length: 9 }, (_, k) => reg(`video_y2r_0_reg_csc_matrix${k}`));
  const csc = m.every((v) => v !== undefined)
    ? { m: m.map((v) => signed13(v!)), y0: (reg("video_y2r_0_reg_csc_offs_in0") ?? 256) / 16, c0: (reg("video_y2r_0_reg_csc_offs_in1") ?? 2048) / 16 }
    : CSC_709;
  return { w: W, h: H, planes, csc, notes };
}

/** The memory ranges a plane needs: rows down to the crop's bottom (Y, then UV for NV12). */
export function planeRanges(p: PanelPlane): { addr: number; len: number }[] {
  const rows = Math.min(p.h, p.crop.y + p.crop.h);
  const out = [{ addr: p.y, len: rows * p.stride }];
  if (p.fmt === "nv12") out.push({ addr: p.uv!, len: Math.ceil(rows / 2) * p.uvStride! });
  return out;
}

/** Blend the planes (bufs: per plane, its ranges in planeRanges order) into opaque RGBA at the
 *  panel size, as the VOP does without a scaler: each crop 1:1 at its offset. A per-pixel alpha is
 *  a straight one (the VOP multiplies the colour by it: checked against its write-back). */
export function compositePanel(layout: PanelLayout, bufs: Uint8Array[][]): Uint8Array {
  const { w: W, h: H, csc } = layout;
  const out = new Uint8Array(W * H * 4);
  for (let i = 3; i < out.length; i += 4) out[i] = 255;
  const [m0, m1, m2, m3, m4, m5, m6, m7, m8] = csc.m.map((v) => v / 1024);
  layout.planes.forEach((p, n) => {
    const [yb, uvb] = bufs[n];
    const cw = Math.min(p.crop.w, p.w - p.crop.x), ch = Math.min(p.crop.h, p.h - p.crop.y);
    for (let y = 0; y < ch; y++) {
      const oy = p.pos.y + y, sy = p.crop.y + y;
      if (oy < 0 || oy >= H) continue;
      for (let x = 0; x < cw; x++) {
        const ox = p.pos.x + x, sx = p.crop.x + x;
        if (ox < 0 || ox >= W) continue;
        let r: number, g: number, b: number, a = 255;
        if (p.fmt === "nv12") {
          const Y = yb[sy * p.stride + sx] - csc.y0;
          const o = (sy >> 1) * p.uvStride! + (sx & ~1);
          const U = uvb[o] - csc.c0, V = uvb[o + 1] - csc.c0;
          r = m0 * Y + m1 * U + m2 * V; g = m3 * Y + m4 * U + m5 * V; b = m6 * Y + m7 * U + m8 * V;
        } else {
          const o = sy * p.stride + sx * 4;   // B G R A in memory
          b = yb[o]; g = yb[o + 1]; r = yb[o + 2];
          if (p.fmt === "bgra") a = yb[o + 3];
        }
        const d = (oy * W + ox) * 4;
        const k = (p.alpha === "pixel" ? a : p.alpha) / 255;   // NV12 has no pixel alpha: opaque
        out[d] = clamp(r * k + out[d] * (1 - k)); out[d + 1] = clamp(g * k + out[d + 1] * (1 - k)); out[d + 2] = clamp(b * k + out[d + 2] * (1 - k));
      }
    }
  });
  return out;
}

const clamp = (v: number) => (v < 0 ? 0 : v > 255 ? 255 : Math.round(v));

/** Box-filter an RGBA picture down by an integer factor. */
export function downscale(w: number, h: number, rgba: Uint8Array, s: number): { w: number; h: number; rgba: Uint8Array } {
  if (s <= 1) return { w, h, rgba };
  const ow = Math.floor(w / s), oh = Math.floor(h / s), out = new Uint8Array(ow * oh * 4);
  for (let y = 0; y < oh; y++)
    for (let x = 0; x < ow; x++)
      for (let c = 0; c < 4; c++) {
        let sum = 0;
        for (let dy = 0; dy < s; dy++) for (let dx = 0; dx < s; dx++) sum += rgba[((y * s + dy) * w + x * s + dx) * 4 + c];
        out[(y * ow + x) * 4 + c] = Math.round(sum / (s * s));
      }
  return { w: ow, h: oh, rgba: out };
}

/** Read physical memory ranges in one shell call (whole pages, trimmed here). */
async function readPhys(dev: Device, ranges: { addr: number; len: number }[]): Promise<Uint8Array[]> {
  const reads = ranges.map((r) => {
    const off = r.addr % 4096, pages = Math.ceil((off + r.len) / 4096);
    return { off, pages, len: r.len, cmd: `dd if=/dev/mem bs=4096 skip=${Math.floor(r.addr / 4096)} count=${pages} 2>/dev/null` };
  });
  const file = shotFile("/data/local/tmp");
  let raw: Uint8Array;
  try {
    const dd = await dev.sh(`{ ${reads.map((r) => r.cmd).join("; ")}; } > ${file}`);
    if (dd.code !== 0) throw new Error(`no panel shot: reading /dev/mem failed (${dd.out.trim()})`);
    raw = await dev.pull(file);
  } finally { await dev.sh(`rm -f ${file}`); }
  let at = 0;
  return reads.map((r) => {
    if (raw.length < at + r.off + r.len) throw new Error("no panel shot: short read from /dev/mem");
    const b = raw.subarray(at + r.off, at + r.off + r.len);
    at += r.pages * 4096;
    return b;
  });
}

/** What the panel shows right now (video, cameras, UI): the display's own output, or its layers
 *  blended here where it has none (then `notes` says so, and motion may tear). No session needed. */
export async function panelShot(dev: Device, opts: { scale?: number } = {}): Promise<Shot> {
  const scale = SCALES.includes(opts.scale ?? 1) ? (opts.scale ?? 1) : 1;
  const out = await readOutput(dev);
  if (typeof out !== "string") return { ...downscale(out.w, out.h, out.rgba, scale), scale, notes: [] };
  const st = await dev.sh("cat /proc/display/status 2>/dev/null; echo __tg_part__; cat /proc/display/regcfg; echo __tg_part__; cat /proc/display/plane");
  if (st.code !== 0) throw new Error(`no panel shot: cannot read /proc/display (${st.out.trim()})`);
  const [status, regcfg, plane] = st.out.split("__tg_part__");
  const layout = parsePanelLayout(regcfg, plane, status);
  if (!/^VOP 0\b/m.test(status)) layout.notes.push("whether every plane is on the panel is not known: /proc/display/status cannot be read");
  if (!layout.planes.length) throw new Error("no panel shot: VOP 0 has no enabled plane with a readable buffer");
  const ranges = layout.planes.map(planeRanges);
  const flat = await readPhys(dev, ranges.flat());
  let k = 0;
  const bufs = ranges.map((rs) => rs.map(() => flat[k++]));
  const shot = downscale(layout.w, layout.h, compositePanel(layout, bufs), scale);
  return { ...shot, scale, notes: [`put together from the display's layers: ${out}`, ...layout.notes] };
}
