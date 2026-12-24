import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { mkdtempSync, openSync, closeSync, readFileSync, readdirSync, renameSync, rmSync, writeFileSync, writeSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import type { Device } from "../src/device.ts";
import { compositePanel, downscale, panelShot, parsePanelLayout, parseRegcfg, planeRanges, type PanelLayout } from "../src/screen.ts";

// /proc/display/regcfg and /proc/display/plane as the goggles print them in the 720p mode with
// the front cameras live (trimmed; addresses are in 16-byte units)
const REG = (vop0: Record<string, string> = {}) => {
  const r: Record<string, string> = {
    frame_fmt0_vactive: "720", frame_fmt0_hactive: "1280",
    video_fmt_fmt: "29", video_res_vsize: "720", video_res_hsize: "1280",
    video_rd_y_y_addr_addr: "36807168", video_rd_u_u_addr_addr: "36887808",
    video_y_stride_stride: "1792", video_uv_stride_stride: "1792",
    video_crop_en: "1", video_crop_voffset: "0", video_crop_hoffset: "0", video_crop_size_v: "720", video_crop_size_h: "1132",
    video_y2r_0_reg_csc_matrix0: "1192", video_y2r_0_reg_csc_matrix1: "0", video_y2r_0_reg_csc_matrix2: "1836",
    video_y2r_0_reg_csc_matrix3: "1192", video_y2r_0_reg_csc_matrix4: "7974", video_y2r_0_reg_csc_matrix5: "7646",
    video_y2r_0_reg_csc_matrix6: "1192", video_y2r_0_reg_csc_matrix7: "2163", video_y2r_0_reg_csc_matrix8: "0",
    video_y2r_0_reg_csc_offs_in0: "256", video_y2r_0_reg_csc_offs_in1: "2048",
    gfx_fmt_fmt: "[ 6,6]", gfx_res_vsize: "[ 720,1080]", gfx_res_hsize: "[ 1280,1920]",
    gfx_rd_y_y_addr_addr: "[ 50947328,48323840]", gfx_y_stride_stride: "[ 5120,7680]",
    gfx_crop_en: "[ 1,0]", gfx_crop_voffset: "[ 0,0]", gfx_crop_hoffset: "[ 0,0]", gfx_crop_size_v: "[ 720,0]", gfx_crop_size_h: "[ 1280,0]",
    gfx_offset_voffset: "[ 0,0]", gfx_offset_hoffset: "[ 0,0]", gfx_alg_global_alpha_en: "[ 0,0]", gfx_alg_alpha: "[ 255,255]", gfx_alg_alg_sel: "[ 0,0]",
    video_offset_voffset: "0", video_offset_hoffset: "0", video_alg_global_alpha_en: "1", video_alg_alpha: "255", video_alg_alg_sel: "0",
    video_alg_dm_en: "0", peaking_ctrl_en: "0", zebra_ctrl_en: "0", fcolor_ctrl_en: "0", clip_dp_ctrl_en: "0",
    ...vop0,
  };
  const body = Object.entries(r).map(([k, v]) => `\t\t"${k}" : ${v} ,`).join("\n");
  return `================vop_id: 0===============\n{\n\t"lcdc" : {\n${body}\n\t\t"clip_gamma" : : { 0 0 0 }\n\t}\n}\n` +
    `================vop_id: 1===============\n{\n\t"lcdc" : {\n\t\t"frame_fmt0_hactive" : 640 ,\n\t}\n}\n`;
};
const PLANE = `VOP 0 - vop_lcdc0:
\tplane 4 - video:
\t\tstatus   : user enabled, actually enabled, src: offline
\t\tframe    : res: 1280x720, fmt: yuv420sp-8, idx: 32427, phy: 0x23554000
\t\tblending : pos: 0-0, order: 0, alpha: 255, alg: 0
\tplane 5 - gfx0:
\t\tstatus   : user enabled, actually enabled, src: offline
\t\tframe    : res: 1280x720, fmt: argb8888, idx: 0, phy: 0x30965000
\t\tblending : pos: 0-0, order: 1, alpha: pixel, alg: 0
\tplane 6 - gfx1:
\t\tstatus   : user disabled, actually disabled, src: offline
\t\tframe    : no input frame
\tplane 7 - wrb:
\t\tstatus   : user disabled, actually disabled, src: offline
\t\tframe    : no input frame
VOP 1 - vop_lcdc1:
\tplane 4 - video:
\t\tstatus   : user enabled, actually enabled, src: offline
`;

test("regcfg: one VOP's scalars and arrays, malformed lines skipped", () => {
  const r = parseRegcfg(REG(), 0);
  assert.deepEqual(r.get("video_y_stride_stride"), [1792]);
  assert.deepEqual(r.get("gfx_y_stride_stride"), [5120, 7680]);
  assert.equal(r.has("clip_gamma"), false);
  assert.deepEqual(parseRegcfg(REG(), 1).get("frame_fmt0_hactive"), [640]);
});

test("panel layout: from the registers, enabled planes bottom first", () => {
  const l = parsePanelLayout(REG(), PLANE);
  assert.deepEqual([l.w, l.h, l.notes], [1280, 720, []]);
  const [v, g] = l.planes;
  assert.deepEqual([v.id, v.fmt, v.y, v.uv, v.stride, v.alpha, v.crop], [4, "nv12", 0x231a2000, 0x231a2000 + 1792 * 720, 1792, 255, { x: 0, y: 0, w: 1132, h: 720 }]);
  assert.deepEqual([g.id, g.fmt, g.y, g.stride, g.alpha], [5, "bgra", 0x30965000, 5120, "pixel"]);
  assert.deepEqual(planeRanges(v), [{ addr: v.y, len: 1792 * 720 }, { addr: v.uv, len: 1792 * 360 }]);
  assert.deepEqual(l.csc, { m: [1192, 0, 1836, 1192, -218, -546, 1192, 2163, 0], y0: 16, c0: 128 });
});

test("panel layout: effects the blend lacks are noted", () => {
  const l = parsePanelLayout(REG({ zebra_ctrl_en: "1", video_alg_dm_en: "1" }), PLANE);
  assert.deepEqual(l.notes, ["dimming is on in the display and not drawn", "zebra is on in the display and not drawn"]);
});

test("panel layout: a plane without a place is left out and noted", () => {
  const status = "VOP 0 - vop_lcdc0:\n\tplane 4 - video: order  0, used by pid 1\n\tplane 5 -  gfx0: order -1, used by pid 2\n" +
    "VOP 1 - vop_lcdc1:\n\tplane 4 - video: order -1, used by pid 1\n";
  const l = parsePanelLayout(REG(), PLANE, status);
  assert.deepEqual(l.planes.map((p) => p.id), [4]);
  assert.deepEqual(l.notes, ["plane 5 (gfx0) is not on the panel: another plane has its place"]);
});

/** The shell part runs for real, on a stand-in for /proc/display and /dev/mem. */
const POSIX = { skip: process.platform === "win32" && "needs a POSIX shell" };
class FakeDisplay implements Device {
  readonly label = "fake display";
  readonly dir = mkdtempSync(join(tmpdir(), "tg-screen-"));
  /** what stands for the goggles' /tmp */
  tmp = this.dir;
  file(name: string, data: string | Uint8Array): void {
    writeFileSync(join(this.dir, "new"), data);
    renameSync(join(this.dir, "new"), join(this.dir, name));   // whole or not at all, as a /proc read
  }
  sh(cmd: string): Promise<{ out: string; code: number }> {
    const local = cmd.replace(/\/proc\/display\/|\/dev\/(?=mem)|\/data\/local\/tmp\/|\/tmp\//g, (p) => `${p === "/tmp/" ? this.tmp : this.dir}/`);
    return new Promise((done) => {
      const p = spawn("sh", ["-c", local], { stdio: ["ignore", "pipe", "ignore"] });
      let out = "";
      p.stdout.on("data", (d) => { out += d; });
      p.on("close", (code) => done({ out, code: code ?? -1 }));
    });
  }
  push(): Promise<void> { throw new Error("read-only"); }
  async pull(path: string): Promise<Uint8Array> { return new Uint8Array(readFileSync(join(this.dir, path.split("/").pop()!))); }
}

/** PLANE with the write-back on, at frame `n`, writing `frame` or between two. */
const writeBack = (n: number, frame: string | null) => PLANE.replace(/plane 7[^]*?(?=VOP 1)/, "plane 7 - wrb:\n\t\tstatus   : user enabled, actually enabled, src: offline\n" +
  `\t\tframe    : ${frame ?? "no free buffer or write done"}\n` +
  `\t\t           frame cnt: ${n}, in queue: 0, out queue: 1\n\t\t           frame total drop: 0, repeat: 0, total repeat: 9\n\t\twrb ref  : none-0\n`);

test("panel shot: one finished frame of the display's own output, never a half-written one", POSIX, async () => {
  const d = new FakeDisplay(), W = 64, H = 32, LEN = W * H * 4, BASE = 4096;   // 2 pages a frame
  d.file("mem", new Uint8Array(BASE + 5 * LEN));
  const mem = openSync(join(d.dir, "mem"), "r+");
  const paint = (n: number, from: number, to: number) => {
    const px = new Uint8Array(to - from);
    for (let i = 0; i < px.length; i += 4) px.set([n % 256, 2, 3, 0], i);
    writeSync(mem, px, 0, px.length, BASE + (n % 5) * LEN + from);
  };
  const plane = (n: number, writing: boolean) => d.file("plane", writeBack(n, writing ? `res: ${W}x${H}, fmt: rgb888-i32, idx: ${n % 5}, phy: 0x${(BASE + (n % 5) * LEN).toString(16)}` : null));
  let step = 200;   // two steps a frame: the first half with the buffer shown, then the rest and the next count
  const tick = () => {
    const n = step >> 1;
    if (step++ % 2 === 0) { plane(n, true); paint(n, 0, LEN / 2); } else { paint(n, LEN / 2, LEN); plane(n + 1, false); }
  };
  tick();
  const timer = setInterval(tick, 20);
  try {
    for (const s of [await panelShot(d), await panelShot(d), await panelShot(d), ...await Promise.all([panelShot(d), panelShot(d)])]) {
      assert.deepEqual([s.w, s.h, s.notes], [W, H, []]);
      const [r, g, b, a] = s.rgba;
      assert.deepEqual([r, g, a], [3, 2, 255]);   // BGRx in memory
      assert.ok(b >= 100 && s.rgba.every((v, k) => v === [r, g, b, a][k % 4]), "one frame only");
    }
  } finally { clearInterval(timer); closeSync(mem); rmSync(d.dir, { recursive: true, force: true }); }
});

/** One plane to blend, gfx0: 2x2, one colour (the video lost its place). */
const blendable = (d: FakeDisplay) => {
  d.file("regcfg", REG({ frame_fmt0_vactive: "2", frame_fmt0_hactive: "2", gfx_res_vsize: "[ 2,2]", gfx_res_hsize: "[ 2,2]", gfx_crop_en: "[ 0,0]",
    gfx_rd_y_y_addr_addr: "[ 256,256]", gfx_y_stride_stride: "[ 8,8]" }));
  d.file("status", "VOP 0 - vop_lcdc0:\n\tplane 4 - video: order -1, used by pid 1\n\tplane 5 -  gfx0: order  0, used by pid 2\nVOP 1 - vop_lcdc1:\n");
  const mem = new Uint8Array(8192);
  for (let i = 4096; i < 4096 + 16; i += 4) mem.set([10, 20, 30, 255], i);
  d.file("mem", mem);
};

test("panel shot: the layers are blended without /proc/display/status too, and that is noted", POSIX, async () => {
  const d = new FakeDisplay();
  try {
    blendable(d);
    rmSync(join(d.dir, "status"));
    d.file("plane", PLANE.replace("user enabled, actually enabled", "user disabled, actually disabled"));   // the video, the first one
    const s = await panelShot(d);
    assert.deepEqual([s.w, s.h, ...s.rgba.subarray(0, 4)], [2, 2, 30, 20, 10, 255]);
    assert.match(s.notes.at(-1)!, /^whether every plane is on the panel is not known/);
  } finally { rmSync(d.dir, { recursive: true, force: true }); }
});

for (const [why, plane, tmp, note] of [
  ["the display writes none", PLANE, true, "the display does not write its output back in this mode"],
  ["a frame never finishes", writeBack(7, "res: 2x2, fmt: rgb888-i32, idx: 2, phy: 0x1000"), true, "no finished frame of the display's output could be read"],
  ["the copy fails", null, false, "the display's output could not be copied to /tmp"],
] as const) test(`panel shot: its layers are blended, and that is noted, when ${why}`, POSIX, async () => {
  const d = new FakeDisplay();
  let n = 0;
  const next = () => d.file("plane", plane ?? writeBack(++n, "res: 2x2, fmt: rgb888-i32, idx: 2, phy: 0x1000"));
  if (!tmp) d.tmp = join(d.dir, "missing");
  blendable(d);
  next();
  const timer = setInterval(next, 20);
  try {
    const s = await panelShot(d);
    assert.deepEqual([s.w, s.h, ...s.rgba.subarray(0, 4)], [2, 2, 30, 20, 10, 255]);
    assert.deepEqual(s.notes, [`put together from the display's layers: ${note}`, "plane 4 (video) is not on the panel: another plane has its place"]);
    assert.deepEqual(readdirSync(d.dir).filter((name) => name.startsWith("tg-panel")), [], "no copy stays");
  } finally { clearInterval(timer); rmSync(d.dir, { recursive: true, force: true }); }
});

test("panel layout: no frame size is an error", () => {
  assert.throws(() => parsePanelLayout("nothing", PLANE), /frame size/);
});

test("composite: strided NV12 under straight-alpha UI, outside the crop black", () => {
  const W = 4, H = 2, S = 8;   // video stride wider than the picture, as on the goggles
  const layout: PanelLayout = {
    w: W, h: H, notes: [], csc: { m: [1192, 0, 1836, 1192, -218, -546, 1192, 2163, 0], y0: 16, c0: 128 },
    planes: [
      { id: 4, name: "video", fmt: "nv12", w: 4, h: 2, y: 0, stride: S, uv: 0, uvStride: S, crop: { x: 0, y: 0, w: 2, h: 2 }, pos: { x: 0, y: 0 }, order: 0, alpha: 255 },
      { id: 5, name: "gfx0", fmt: "bgra", w: W, h: H, y: 0, stride: W * 4, crop: { x: 0, y: 0, w: W, h: H }, pos: { x: 0, y: 0 }, order: 1, alpha: "pixel" },
    ],
  };
  const yb = new Uint8Array(S * 2).fill(7);   // junk past the picture
  yb.fill(235, 0, 4); yb.fill(235, S, S + 4);
  const uvb = new Uint8Array(S).fill(128);
  const ui = new Uint8Array(W * H * 4);
  ui.set([0, 0, 128, 128], 4);                // pixel (1,0): red 128 at half alpha
  const out = compositePanel(layout, [[yb, uvb], [ui]]);
  assert.deepEqual([...out.subarray(0, 4)], [255, 255, 255, 255]);
  assert.deepEqual([...out.subarray(4, 8)], [191, 127, 127, 255]);
  assert.deepEqual([...out.subarray(8, 12)], [0, 0, 0, 255]);
  assert.deepEqual([...out.subarray(W * 4, W * 4 + 4)], [255, 255, 255, 255]);   // row 1 found via the stride
});

test("downscale: box filter", () => {
  const d = downscale(2, 2, new Uint8Array([0, 0, 0, 255, 100, 100, 100, 255, 200, 200, 200, 255, 100, 100, 100, 255]), 2);
  assert.deepEqual([d.w, d.h, ...d.rgba], [1, 1, 100, 100, 100, 255]);
});
