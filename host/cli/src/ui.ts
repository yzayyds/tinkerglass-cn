// `tg ui`: drive the goggles' console by meaning, checked against the state the goggles report
// (host/core/src/ui.ts).
import { readFileSync, writeFileSync } from "node:fs";
import type { Device } from "../../core/src/device.ts";
import { encodePng } from "../../core/src/png.ts";
import { screenshot } from "../../core/src/screen.ts";
import { deviceTransport, predicateArgs, runUiCommand, runUiScript, UI_COMMANDS, UiDriver, UiError } from "../../core/src/ui.ts";
import { withGoggles } from "./commands.ts";
import { register, type Args } from "./registry.ts";

const flagStr = (a: Args, k: string) => (typeof a.flags.get(k) === "string" ? String(a.flags.get(k)) : undefined);
const allowList = (v: string | undefined) => (v ?? "").split(",").map((s) => s.trim()).filter(Boolean);

async function snapTo(dev: Device, file: string, scale = 2) {
  const shot = await screenshot(dev, { scale });
  writeFileSync(file, Buffer.from(encodePng(shot.w, shot.h, shot.rgba)));
}

register("ui", {
  summary: "drive the goggles' console by meaning, each step checked against the state the goggles report (no screenshots): " +
    "state, open, close, back, home, tab <tab>, go <Tab/Row/...>, select <row>, ok, set <row> <value>, press <KEY>..., " +
    "wait <predicate> [--timeout=ms], expect <predicate>, run <script|->. OK on a row or dialog marked dangerous needs --allow=<label>. docs/dev.md \"Driving the UI\"",
  usage: "tg ui <command> [args] [--allow=label,...] [--snap=file.png] [--verbose] [--adb]",
  run: async (a, out) => {
    const [sub, ...rest] = a.pos;
    if (!sub) throw new Error(`usage: tg ui <command> (${UI_COMMANDS} run)`);
    return withGoggles(a, async ({ dev }) => {
      const t0 = Date.now();
      const log = a.flags.has("verbose") && !a.json ? (s: string) => out(s) : undefined;
      const d = new UiDriver(deviceTransport(dev), { allow: allowList(flagStr(a, "allow")), log });
      const snap = (file: string) => snapTo(dev, file, Number(flagStr(a, "scale") ?? 2));
      const file = flagStr(a, "snap");
      try {
        if (sub === "run") {
          const script = rest[0];
          if (!script) throw new Error("usage: tg ui run <script|->");
          const text = script === "-" ? readFileSync(0, "utf8") : readFileSync(script, "utf8");
          const steps = await runUiScript(d, text, a.json ? () => {} : (s) => out(s), { snap });
          const ok = steps.every((s) => s.ok);
          // after a failed step the goggles may be gone: then the status matters, not the picture
          const shot = file ? await snap(file).then(() => true, (e) => { if (ok) throw e; return false; }) : false;
          out(`${ok ? "ok" : "failed"}: ${steps.length} step(s) in ${Date.now() - t0} ms${shot ? `\n${file}` : ""}`, { ok, steps, state: d.state, snap: shot ? file : undefined });
          return ok ? 0 : 1;
        }
        const timeout = flagStr(a, "timeout");
        const args = sub === "expect" || sub === "wait" ? predicateArgs(rest) : rest;
        const human = await runUiCommand(d, [sub, ...args, ...(timeout ? [`--timeout=${timeout}`] : [])], { snap });
        if (file) await snap(file);
        out(`${human}${a.flags.has("verbose") ? `\n(${Date.now() - t0} ms)` : ""}${file ? `\n${file}` : ""}`, { ok: true, state: d.state, ms: Date.now() - t0, snap: file });
        return 0;
      } catch (e) {
        if (!(e instanceof UiError)) throw e;
        out(`error: ${e.message}`, { ok: false, error: e.message, state: e.state });
        return 1;
      } finally {
        await d.end();
      }
    });
  },
});
