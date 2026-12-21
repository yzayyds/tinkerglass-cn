// tg dev check — static compatibility check for mods against a target profile (default N3).
// Works on a mod checkout (--dir), a standalone release archive (--release), or the mods in
// this tree (no argument). No device, NDK or adb needed; exit code 1 when any error is found
// (with --strict, a warning fails too).
import { readFileSync } from "node:fs";
import { join, relative, resolve } from "node:path";
import {
  COMPAT_RULES, checkModDir, checkRelease, discoverModDirs, getCompatProfile,
  relativeModPath, type CompatReport, type CompatTarget,
} from "../../core/src/mod/compat.ts";
import { DEV, register, requireCheckout, ROOT, type Args, type Out } from "./registry.ts";

const FLAGS = new Set(["dir", "release", "target", "firmware", "strict", "list-rules", "json"]);

function modId(dir: string): string {
  let fallback = dir.split(/[\\/]/).pop() ?? dir;
  try {
    const raw = JSON.parse(readFileSync(join(dir, "mod.json"), "utf8")) as { id?: unknown };
    if (typeof raw.id === "string" && raw.id) fallback = raw.id;
  } catch { /* checkModDir reports the invalid manifest */ }
  return fallback;
}

function rulesText(): string {
  const lines = ["Compatibility rules (--target picks the profile; rules without a target apply to all):"];
  for (const r of COMPAT_RULES) {
    const targets = r.targets?.join(",") ?? "all";
    lines.push(`  ${r.id} [${r.severity}] (${targets}) — ${r.title}`);
  }
  return lines.join("\n");
}

function reportText(label: string, r: CompatReport): string {
  const mod = r.mod ? `${r.mod.id} ${r.mod.version}` : "invalid mod";
  const count = r.summary.errors + r.summary.warnings;
  const state = !r.ok ? "INCOMPATIBLE" : r.summary.warnings ? "compatible (with warnings)" : "compatible";
  const lines = [`${label} (${mod}): ${state} — ${r.summary.errors} error(s), ${r.summary.warnings} warning(s)`];
  for (const i of r.issues) {
    const where = i.file ? `${i.file}${i.line ? `:${i.line}` : ""}: ` : "";
    lines.push(`  ${i.severity.padEnd(7)} ${i.rule}  ${where}${i.message}`);
    if (i.hint) lines.push(`          hint: ${i.hint}`);
  }
  return lines.join("\n");
}

register(`${DEV}check`, {
  summary: "check mods for N3 (or G3) compatibility: manifest platform/SDK ranges, N3 source hazards and built ELF artifacts; static, no device or NDK needed",
  usage: "tg dev check [mod ...] [--dir=<checkout>] [--release=<tinkerglass-mod.zip>] [--target=n3|g3] [--firmware=<ver>] [--strict] [--list-rules]",
  run: async (a: Args, out: Out) => {
    for (const flag of a.flags.keys())
      if (!FLAGS.has(flag)) throw new Error(`unknown check option --${flag}`);

    if (a.flags.has("list-rules")) {
      const rules = COMPAT_RULES.map((r) => ({
        id: r.id, title: r.title, description: r.description, severity: r.severity,
        targets: r.targets ?? (["n3", "g3"] as CompatTarget[]),
      }));
      out(rulesText(), { ok: true, rules });
      return 0;
    }

    const targetFlag = a.flags.get("target");
    if (targetFlag !== undefined && (typeof targetFlag !== "string" || !["n3", "g3"].includes(targetFlag)))
      throw new Error("--target must be n3 or g3");
    const target = (typeof targetFlag === "string" ? targetFlag : "n3") as CompatTarget;
    const firmwareFlag = a.flags.get("firmware");
    if (firmwareFlag !== undefined && (typeof firmwareFlag !== "string" || !firmwareFlag))
      throw new Error("--firmware needs a firmware version, e.g. --firmware=01.00.0900");
    const firmware = typeof firmwareFlag === "string" ? firmwareFlag : undefined;
    const strict = a.flags.has("strict");
    const dirFlag = a.flags.get("dir"), releaseFlag = a.flags.get("release");
    if (dirFlag !== undefined && releaseFlag !== undefined) throw new Error("use either --dir or --release, not both");
    if ((dirFlag !== undefined || releaseFlag !== undefined) && a.pos.length)
      throw new Error("pass mod names only when checking this tree (without --dir/--release)");

    const profile = getCompatProfile(target, firmware);
    const entries: { label: string; report: CompatReport }[] = [];

    if (typeof dirFlag === "string" && dirFlag) {
      const dir = resolve(dirFlag);
      const label = relative(process.cwd(), dir) || ".";
      entries.push({ label, report: checkModDir(dir, { target, firmware }) });
    } else if (typeof releaseFlag === "string" && releaseFlag) {
      const file = resolve(releaseFlag);
      const zip = new Uint8Array(readFileSync(file));
      entries.push({ label: relative(process.cwd(), file) || file, report: await checkRelease(zip, { target, firmware }) });
    } else {
      if (dirFlag !== undefined) throw new Error("--dir needs a mod checkout");
      if (releaseFlag !== undefined) throw new Error("--release needs a tinkerglass-mod.zip archive");
      requireCheckout("tg dev check without --dir or --release");
      // default repo check covers the optional mods under mods/; core modules are first-party and
      // N3-verified as part of the runtime. Use --dir for any other checkout (including core).
      const mods = discoverModDirs(ROOT)
        .map((dir) => ({ dir, label: relativeModPath(ROOT, dir), id: modId(dir) }))
        .filter((m) => m.label.startsWith("mods/"));
      if (a.pos.length) {
        const wanted = new Set(a.pos);
        const chosen = mods.filter((m) => wanted.has(m.id));
        for (const id of wanted)
          if (!chosen.some((m) => m.id === id)) throw new Error(`no mod ${JSON.stringify(id)} in this tree (mods: ${mods.map((m) => m.id).join(", ")})`);
        for (const m of chosen)
          entries.push({ label: m.label, report: checkModDir(m.dir, { target, firmware }) });
      } else {
        for (const m of mods)
          entries.push({ label: m.label, report: checkModDir(m.dir, { target, firmware }) });
      }
    }

    const checked = entries.length;
    const compatible = entries.filter((e) => e.report.ok).length;
    const errors = entries.reduce((n, e) => n + e.report.summary.errors, 0);
    const warnings = entries.reduce((n, e) => n + e.report.summary.warnings, 0);
    const info = entries.reduce((n, e) => n + e.report.summary.info, 0);
    const failed = entries.some((e) => !e.report.ok || (strict && e.report.summary.warnings > 0));
    const summary = { checked, compatible, incompatible: checked - compatible, errors, warnings, info };
    const header = `${profile.name}: ${profile.platform}, firmware ${profile.firmware}, SDK ${profile.sdk}${strict ? " (strict)" : ""}`;
    const footer = `${checked} mod(s) checked: ${compatible} compatible, ${summary.incompatible} incompatible (${errors} error(s), ${warnings} warning(s))`;
    const human = [header, ...entries.map((e) => reportText(e.label, e.report)), footer].join("\n");
    const data = {
      ok: !failed, target: profile.target, platform: profile.platform, firmware: profile.firmware, sdk: profile.sdk,
      strict, summary, reports: entries.map((e) => ({ label: e.label, ...e.report })),
    };
    out(human, data);
    return failed ? 1 : 0;
  },
});
