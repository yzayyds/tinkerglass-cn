// The web panel's encoder choice (web/encoder.ts): explicit choices are honoured or refused,
// only Auto falls back, and the probe finds encoders that a single probe at the stream's frame
// rate would miss (Chromium's hardware frame-rate limits).
import assert from "node:assert/strict";
import { test } from "node:test";
import { avcLevel, codecStrings, configs, describe, framerates, hevcLevel, order, refusal, select, type Probe, type Want } from "../web/encoder.ts";

const want = (p: Partial<Want> = {}): Want => ({ codec: "auto", accel: "auto", fps: 100, bitrate: 20e6, width: 1920, height: 1080, ...p });
const hw = (c: VideoEncoderConfig) => c.hardwareAcceleration === "prefer-hardware";
const isHevc = (c: VideoEncoderConfig) => c.codec.startsWith("hvc1");

/** A browser like Chromium: hardware accepted up to maxFps, software up to anything. */
const browser = (o: { hw264?: number; hw265?: number; sw264?: boolean; sw265?: boolean; cbr?: boolean; only?: string[] }): Probe =>
  async (c) => {
    if (o.only && !o.only.includes(c.codec)) return false;
    if (o.cbr === false && c.bitrateMode === "constant") return false;
    const fr = c.framerate ?? 30;
    if (hw(c)) { const max = isHevc(c) ? o.hw265 : o.hw264; return max !== undefined && fr <= max; }
    return isHevc(c) ? !!o.sw265 : !!o.sw264;
  };

test("levels fit 1080p at the frame rate", () => {
  assert.equal(avcLevel(1920, 1080, 30), 40);
  assert.equal(avcLevel(1920, 1080, 60), 42);
  assert.equal(avcLevel(1920, 1080, 100), 51);
  assert.equal(hevcLevel(1920, 1080, 60), 123);
  assert.equal(hevcLevel(1920, 1080, 100), 150);
  assert.deepEqual(codecStrings("h264", 1920, 1080, 100).slice(0, 3), ["avc1.640033", "avc1.64002A", "avc1.4D4033"]);
  assert.deepEqual(codecStrings("hevc", 1920, 1080, 100), ["hvc1.1.6.L150.B0", "hvc1.1.6.L153.B0", "hvc1.1.6.L123.B0"]);
  // never a level below 4.0 (Chromium refuses those for 1080p)
  for (const s of codecStrings("h264", 1920, 1080, 30)) assert.ok(parseInt(s.slice(-2), 16) >= 40, s);
});

test("frame-rate hints: the stream's rate first, then the platform limits below it", () => {
  assert.deepEqual(framerates(100), [100, 60, 30]);
  assert.deepEqual(framerates(60), [60, 30]);
  assert.deepEqual(framerates(30), [30]);
  const c = configs(want({ codec: "h264", accel: "hardware" }), "h264", "hardware");
  assert.equal(c[0].framerate, 100);
  assert.equal(c[0].bitrateMode, "constant");
  assert.ok(c.every((x) => x.config.hardwareAcceleration === "prefer-hardware" && x.config.latencyMode === "realtime"));
  assert.ok(c.every((x) => (x.config as { avc?: { format: string } }).avc?.format === "annexb"));
});

test("explicit choices are the only ones tried", () => {
  assert.deepEqual(order({ codec: "hevc", accel: "hardware" }), [["hevc", "hardware"]]);
  assert.deepEqual(order({ codec: "h264", accel: "auto" }), [["h264", "hardware"], ["h264", "software"]]);
  assert.deepEqual(order({ codec: "auto", accel: "auto" }),
    [["hevc", "hardware"], ["h264", "hardware"], ["hevc", "software"], ["h264", "software"]]);
});

test("an explicit H.265 without hardware H.265 is refused, not switched to H.264", async () => {
  const s = await select(want({ codec: "hevc", accel: "hardware" }), browser({ hw264: 172 }));
  assert.equal(s.candidates.length, 0);
  assert.deepEqual(s.refused, [["hevc", "hardware"]]);
  assert.match(refusal(want({ codec: "hevc", accel: "hardware" }), s.refused), /did not confirm H\.265 hardware.*choose Auto/);
});

test("an explicit hardware encoder is not replaced by software", async () => {
  const s = await select(want({ codec: "h264", accel: "hardware" }), browser({ sw264: true }));
  assert.equal(s.candidates.length, 0);
});

test("Auto falls back and the result says what it picked", async () => {
  const w = want();
  const s = await select(w, browser({ hw264: 172, sw264: true }));
  assert.deepEqual(s.candidates.map((c) => [c.codec, c.accel]), [["h264", "hardware"], ["h264", "software"]]);
  assert.deepEqual(s.refused, [["hevc", "hardware"], ["hevc", "software"]]);
  assert.match(describe(s.candidates[0], w), /^H\.264 hardware, avc1\.640033, CBR \(Auto picked the codec and encoder\)$/);
});

test("a hardware encoder that advertises 30 fps is found (VA-API, Media Foundation without a rate)", async () => {
  // the old panel probed only at the stream's rate and said "no hardware encoder" here
  const w = want({ codec: "h264", accel: "hardware" });
  const s = await select(w, browser({ hw264: 30 }));
  assert.equal(s.candidates.length, 1);
  assert.equal(s.candidates[0].framerate, 30);
  assert.equal(s.candidates[0].config.framerate, 30);
  assert.match(describe(s.candidates[0], w), /rate hint 30 fps/);
  assert.doesNotMatch(describe(s.candidates[0], w), /Auto/);
});

test("the stream's own rate wins when the encoder confirms it", async () => {
  const s = await select(want({ codec: "hevc", accel: "hardware" }), browser({ hw265: 300 }));
  assert.equal(s.candidates[0].framerate, 100);
  assert.equal(s.candidates[0].config.codec, "hvc1.1.6.L150.B0");
});

test("VBR when the encoder offers no CBR; other profiles when it takes only some strings", async () => {
  const s = await select(want({ codec: "h264", accel: "hardware" }), browser({ hw264: 120, cbr: false, only: ["avc1.42E033"] }));
  assert.equal(s.candidates[0].bitrateMode, "variable");
  assert.equal(s.candidates[0].config.codec, "avc1.42E033");
  assert.equal(s.candidates[0].framerate, 100);
});

test("a probe that throws (unknown codec string) counts as not confirmed", async () => {
  const s = await select(want({ codec: "hevc", accel: "auto" }), async (c) => { if (isHevc(c) && hw(c)) throw new TypeError("x"); return isHevc(c); });
  assert.deepEqual(s.candidates.map((c) => c.accel), ["software"]);
});
