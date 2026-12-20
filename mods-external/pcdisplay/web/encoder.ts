// encoder.ts — which WebCodecs encoder configuration the PC Display panel uses.
//
// The user picks a codec (H.264, H.265, Auto) and an encoder (hardware, software, Auto). An
// explicit choice is honoured or refused with the reason; only Auto falls back, and the panel
// shows what it picked. Within one codec and encoder the panel still tries several profiles,
// levels, rate-control modes and frame-rate hints, because that is where browsers differ:
//
// - Chromium refuses a hardware configuration whose `framerate` is above what the platform
//   encoder advertises, and some advertise little: VA-API (Linux) always 30 fps, Media
//   Foundation (Windows) 30 fps when the driver reports no macroblock rate. `framerate` is only
//   the rate-control hint (frames are encoded as they come), so a probe at the stream's rate
//   alone says "no hardware" where there is one (the old panel did that).
// - Chromium checks an AVC level only against the frame size (1080p needs 4.0 or higher), not
//   the frame rate; we still name the level the stream needs, for the goggles' decoder.
// - Some encoders offer only CBR or only VBR.
//
// Pure logic (no browser objects), so it runs under node's test runner; the probe is passed in.

export type CodecPref = "auto" | "h264" | "hevc";
export type AccelPref = "auto" | "hardware" | "software";
export type Codec = "h264" | "hevc";
export type Accel = "hardware" | "software";

export interface Want {
  codec: CodecPref;
  accel: AccelPref;
  fps: number;        // frames a second the stream should carry
  bitrate: number;    // bit/s
  width: number;
  height: number;
}

export interface Candidate {
  codec: Codec;
  accel: Accel;
  config: VideoEncoderConfig;
  framerate: number;              // the rate-control hint in `config` (≤ want.fps)
  bitrateMode: "constant" | "variable";
}

/** A probe: does the browser confirm this configuration? (VideoEncoder.isConfigSupported) */
export type Probe = (config: VideoEncoderConfig) => Promise<boolean>;

export const codecName = (c: Codec) => (c === "hevc" ? "H.265" : "H.264");

/** Codecs and encoders in the order they are tried: the explicit one, or Auto's preference. */
export function order(w: Pick<Want, "codec" | "accel">): [Codec, Accel][] {
  // Auto: hardware first (software rarely keeps up at 1080p), H.265 first (better picture per
  // bit; the goggles decode both in hardware)
  const codecs: Codec[] = w.codec === "auto" ? ["hevc", "h264"] : [w.codec];
  const accels: Accel[] = w.accel === "auto" ? ["hardware", "software"] : [w.accel];
  return accels.flatMap((a) => codecs.map((c): [Codec, Accel] => [c, a]));
}

const hex2 = (n: number) => n.toString(16).toUpperCase().padStart(2, "0");

/** H.264 level_idc (×10) for width×height at fps: 4.2 up to 64 fps at 1080p, 5.1, 5.2. */
export function avcLevel(width: number, height: number, fps: number): number {
  const mbs = Math.ceil(width / 16) * Math.ceil(height / 16);
  // [level, MaxMBPS, MaxFS] from H.264 table A-1
  const table: [number, number, number][] = [[40, 245760, 8192], [42, 522240, 8704], [50, 589824, 22080],
    [51, 983040, 36864], [52, 2073600, 36864]];
  for (const [lvl, mbps, fs] of table) if (mbs <= fs && mbs * fps <= mbps) return lvl;
  return 52;
}

/** HEVC general_level_idc (×30): 4.1 up to 66 fps at 1080p, 5.0, 5.1, 5.2. */
export function hevcLevel(width: number, height: number, fps: number): number {
  const samples = width * height;
  // [level ×30, MaxLumaSr, MaxLumaPs] from H.265 table A-8 (Main tier)
  const table: [number, number, number][] = [[120, 66846720, 2228224], [123, 133693440, 2228224],
    [150, 267386880, 8912896], [153, 534773760, 8912896], [156, 1069547520, 8912896]];
  for (const [lvl, sr, ps] of table) if (samples <= ps && samples * fps <= sr) return lvl;
  return 156;
}

/** Codec strings for one codec, best first: the level the stream needs, then common fallbacks. */
export function codecStrings(codec: Codec, width: number, height: number, fps: number): string[] {
  const out: string[] = [];
  const add = (s: string) => { if (!out.includes(s)) out.push(s); };
  if (codec === "hevc") {
    const need = hevcLevel(width, height, fps);
    for (const l of [need, 153, 123]) add(`hvc1.1.6.L${l}.B0`);   // Main
    return out;
  }
  const need = avcLevel(width, height, fps);
  // High, Main, Constrained Baseline; each at the needed level, then at 5.1 and 4.2 for encoders
  // that accept only a few (the level must be ≥ 4.0 for 1080p or Chromium refuses the string)
  for (const p of ["6400", "4D40", "42E0"]) for (const l of [need, 51, 42]) add(`avc1.${p}${hex2(l)}`);
  return out;
}

/** Frame-rate hints to try: the stream's rate, then the common platform limits below it. */
export function framerates(fps: number): number[] {
  return [fps, 60, 30].filter((f, i, a) => f <= fps && a.indexOf(f) === i);
}

/** Every configuration to try for one codec and encoder, best first. */
export function configs(w: Want, codec: Codec, accel: Accel): Candidate[] {
  const out: Candidate[] = [];
  for (const framerate of framerates(w.fps))
    for (const bitrateMode of ["constant", "variable"] as const)
      for (const s of codecStrings(codec, w.width, w.height, w.fps)) {
        const config = {
          codec: s, width: w.width, height: w.height, bitrate: w.bitrate, framerate, bitrateMode,
          latencyMode: "realtime",
          hardwareAcceleration: accel === "hardware" ? "prefer-hardware" : "prefer-software",
          ...(codec === "hevc" ? { hevc: { format: "annexb" } } : { avc: { format: "annexb" } }),
        } as VideoEncoderConfig;
        out.push({ codec, accel, config, framerate, bitrateMode });
      }
  return out;
}

/** The first configuration the probe confirms for one codec and encoder, or null. */
export async function firstConfirmed(w: Want, codec: Codec, accel: Accel, probe: Probe): Promise<Candidate | null> {
  for (const c of configs(w, codec, accel)) {
    let ok = false;
    try { ok = await probe(c.config); } catch { /* an unknown codec string throws in some browsers */ }
    if (ok) return c;
  }
  return null;
}

export interface Selection {
  /** what the browser confirmed, in the order to try (only the explicit pair unless Auto) */
  candidates: Candidate[];
  /** the pairs that were tried and not confirmed, in order */
  refused: [Codec, Accel][];
}

/** One confirmed configuration per codec/encoder pair the choice allows, in order. */
export async function select(w: Want, probe: Probe): Promise<Selection> {
  const candidates: Candidate[] = [], refused: [Codec, Accel][] = [];
  for (const [codec, accel] of order(w)) {
    const c = await firstConfirmed(w, codec, accel, probe);
    if (c) candidates.push(c); else refused.push([codec, accel]);
  }
  return { candidates, refused };
}

/** "H.265 hardware" */
export const pairName = (codec: Codec, accel: Accel) => `${codecName(codec)} ${accel}`;

/** Why nothing can be used, worded as what the browser did not confirm (it may still work). */
export function refusal(w: Want, refused: [Codec, Accel][]): string {
  const what = refused.map(([c, a]) => pairName(c, a)).join(", ");
  const size = `${w.width}x${w.height}`;
  if (w.codec === "auto" && w.accel === "auto")
    return `this browser did not confirm any encoder for ${size} (tried ${what}); use eyepiece-pc`;
  return `this browser did not confirm ${what} encoding for ${size} (also tried lower frame-rate hints ` +
    `and both rate-control modes); choose Auto or another codec/encoder, or use eyepiece-pc`;
}

/** One line for the panel: what will be (or is) used. */
export function describe(c: Candidate, w: Pick<Want, "fps" | "codec" | "accel">): string {
  const parts = [`${pairName(c.codec, c.accel)}`, c.config.codec,
    c.bitrateMode === "constant" ? "CBR" : "VBR"];
  if (c.framerate < w.fps) parts.push(`rate hint ${c.framerate} fps (the browser's limit for it; frames still go at the capture rate)`);
  const auto = [w.codec === "auto" ? "codec" : "", w.accel === "auto" ? "encoder" : ""].filter(Boolean).join(" and ");
  return parts.join(", ") + (auto ? ` (Auto picked the ${auto})` : "");
}
