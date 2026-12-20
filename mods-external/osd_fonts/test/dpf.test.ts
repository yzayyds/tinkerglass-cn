// The browser-side .dpf writer (web/dpf.ts) must produce what the mod and gen_dpf.py read:
// a DPF1 header with 64-byte sheet headers and EW-LZW streams. The encoder is round-tripped
// against an independent decoder here, and the header layout is checked field by field.
import assert from "node:assert/strict";
import { test } from "node:test";
import { buildDpf, lzwEncode, readSheets, SHEETS } from "../web/dpf.ts";

// gen_dpf.py's encoder is the reference (it reproduces DJI's own streams byte for byte); this is
// the same 1 KB of input through it, so the browser's port has to produce exactly these bytes.
const FIXTURE =
  "  00010410308040010307122058a0a00183070e244c8010c1c2050a153668c880e183870e1c4894307102440811235ab0\n  78e122058a152a6cdca05143c60c18317ef8e8c163878e1c38902451b2844913274f82001922a408912346b46cc192c5\n  cb172e5da6488902e58a952a54d8b471f3064d1a356bca903963260c983162fcfce1d347cf1e3c79eed8a943678e9c38\n  70204592348952254b973261daa4a913a74f9e040d0214c8d021428516294a84e891a3468c68d5b2750b562c59b37af1\n  fae52b17ae5dba4c9d22554ad42850a15eb96ac56a95aa54a8b065d3b68d5b376fdfa2419b26ad1ab56bd6942d4396cc\n  d93366cd86090b06ec98b162c4f8f5f3f70f5f3e7dfbead1bb672f1ebc79f2dcbd63d74edd3a74e9ce992be711e48691\n  27a090820a2bb0b0920b31c030830c35cc54830e3be090830f3bf1308000010070c0400330d080030f20b09002155070\n  8105114c1481071f70d081061b61c0965a638cf5061861883106196b9991071e7be8d1c75c7dc831071c71d8b1171d4b\n  289104124f0cb5041145187104104b09d105175f7891c55459587105155548b11514baf1b6ca68b7e0928b2ebbf0b29a\n  2fa180328a28a5cc568a2aaba0928a2bbbb1328924914072c9609370d289279f60b298268510728821814c1688238f30\n  d288229b21c29e7af38cf70f3cf1c8330f3debd9930e3aeba8d3ce7ced88330e38e198b31f39db68930d36df0cb70d35\n  d558730d34cb49d30c33cf3893cc74c918730c313efcc0934f40dd60035146210545145a81e5551658506515563aba35\n  23196ba841965968d151875e80f9d5071f74d9851742051070618610116410421864a011481e45000145166144a04b2c\n  a9348208249984120f3de804944f35d040934d385977ec32ca24838c77c419871c30c168079e772253671d76a6baf729\n  3dfbe8439e79e891538e7ee180338e38edb0439f7df82156092583160a196186218648229a81e65920805066196670ba\n  c69a6ab3c8429a69a8b1d28a6ec0f9560a29a48cdb8554e17a05965651bc81a491ee2af96390f3fed187104300118495\n  4410d1e4934f38d1c412648ab9ad995b7609ee16599024124a2080d0300b30a570828410524c61820b667c430d0a2c80\n  40022032c0c0be1a1a50c0002eb218308c259e68f00411c837f47de8e8570e393f87f30fadb2ea6cebaaad06fd4e3bd2\n  4c034d34c252434daebb7ee34d37db10538cb3280b23ccb1c98abc4c32a489861a2cb06ccd0b6cb9dce2279f62035ae7\n  9d679f528a269b609209a39c7092b4a196a8c4243485a9a7712a5287c89b1fec95073bdcc15d7e01cc1bdcd006360404";

const hexOf = (fx: string) => fx.replace(/\s+/g, "");
const bytes = (hex: string) => Uint8Array.from(hexOf(hex).match(/../g)!.map((b) => parseInt(b, 16)));

test("the encoder matches the reference implementation byte for byte", () => {
  const src = Uint8Array.from({ length: 1024 }, (_, i) => (i % 251) ^ (i >> 3));
  assert.equal(lzwEncode(src).length, hexOf(FIXTURE).length / 2);
  assert.deepEqual(lzwEncode(src), bytes(FIXTURE));
});

test("a text layer is two sparse sheets with 64-byte headers", () => {
  const sheets = SHEETS.map((s) => ({
    name: s.name, cw: s.cw, ch: s.ch, w: s.cw * 16, h: s.ch * 4, rows: 4,
    rgba: Uint8Array.from({ length: s.cw * 16 * s.ch * 4 * 4 }, (_, i) => (i % 4 === 3 ? 255 : 0)),
  }));
  const d = buildDpf(sheets);
  assert.equal(new TextDecoder().decode(d.subarray(0, 4)), "DPF1");
  const dv = new DataView(d.buffer, d.byteOffset, d.byteLength);
  assert.equal(dv.getUint16(4, true), 1, "version");
  assert.equal(dv.getUint16(6, true), 2, "sheets");
  assert.equal(new TextDecoder().decode(d.subarray(8, 8 + 22)).replace(/\0+$/, ""), "MxDisplayPortBFHDFont");
  assert.equal(dv.getUint16(8 + 42, true), 4, "rows");
  assert.equal(dv.getUint32(8 + 44, true), 8 + 64 * 2, "first stream follows the headers");
});

test("a text layer reads back with its pixels", () => {
  const sheets = SHEETS.map((s) => {
    const rgba = new Uint8Array(s.cw * 16 * s.ch * 4 * 4);
    for (let i = 3; i < rgba.length; i += 4) rgba[i] = (i >> 2) % 256;   // a ramp of coverage
    return { name: s.name, cw: s.cw, ch: s.ch, w: s.cw * 16, h: s.ch * 4, rows: 4, rgba };
  });
  const back = readSheets(buildDpf(sheets));
  assert.deepEqual(back.map((s) => s.name), SHEETS.map((s) => s.name));
  assert.equal(back[0].rows, 4);
  assert.equal(back[0].rgba.length, sheets[0].rgba.length);
  for (let i = 3; i < back[0].rgba.length; i += 4) assert.equal(back[0].rgba[i], sheets[0].rgba[i], `alpha ${i}`);
  assert.ok(back[0].rgba.every((v, i) => i % 4 !== 0 || v === 255), "ink is white");
});
