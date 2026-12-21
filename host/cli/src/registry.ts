// Command registry of `tg` (separate module so command files can register
// themselves without an import cycle).
import { readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

/** Set by the npm package's build (host/release/pack-npm.mjs): this file is the compiled CLI, which carries its own bundle and site. */
declare const TG_PACKAGED: boolean | undefined;

/** The npm package (`npm i -g tinkerglass`) rather than a checkout: no sources, no devDependencies, no git. */
export const INSTALLED = typeof TG_PACKAGED !== "undefined" && TG_PACKAGED;

/** A checkout's root; the installed package's root (dist/tg.js is one level below it). */
export const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), INSTALLED ? ".." : "../../..");

export function packageVersion(): string {
  return (JSON.parse(readFileSync(resolve(ROOT, "package.json"), "utf8")) as { version: string }).version;
}

/** `gh` resolves a repository from the working directory; an installed copy is not in one, so it names tinkerglass's. */
export function ghRepo(a: Args): string[] {
  const given = a.flags.get("repo");
  return typeof given === "string" ? ["-R", given] : INSTALLED ? ["-R", "tinkerglass-org/tinkerglass"] : [];
}

/** Commands that build or generate need a checkout; the device commands work from an install. */
export function requireCheckout(what: string): void {
  if (INSTALLED) throw new Error(`${what} needs a checkout: git clone https://github.com/tinkerglass-org/tinkerglass && cd tinkerglass && pnpm install, then pnpm tg …`);
}

export interface Args {
  cmd: string;
  pos: string[];
  flags: Map<string, string | true>;
  modRemovals?: (string | true)[];
  json: boolean;
}

export type Out = (human: string, data?: unknown) => void;

export interface Command {
  summary: string;
  usage: string;
  run: (a: Args, out: Out) => Promise<number> | number;
  /** not listed by `tg help` (an old name kept working) */
  hidden?: boolean;
}

export const commands: Record<string, Command> = {};

export function register(name: string, c: Command) {
  commands[name] = c;
}

/** Commands for developing tinkerglass itself are `tg dev <name>`, registered as "dev <name>". */
export const DEV = "dev ";
export const MOD = "mod ";

/** Keep an old top-level name working, unlisted, for a command that moved under `tg dev`. */
export function alias(old: string, name: string) {
  const c = commands[name];
  commands[old] = {
    ...c, hidden: true,
    run: (a, out) => {
      if (!a.json) process.stderr.write(`(tg ${old} is now tg ${name})\n`);
      return c.run(a, out);
    },
  };
}
