// Driving the goggles' console by meaning: tg_ui writes what an open app shows to the run dir
// (contract files.ui_state, docs/dev.md "Driving the UI"); this reads it, presses keys through the
// same input devices as `tg dev key`, and waits after every key until the app says it handled it.
import { launchApp } from "./apps.ts";
import { device, devPath } from "./contract.ts";
import { retrying, shq, sleep, type Device } from "./device.ts";
import { keyScript, type KeyName } from "./input.ts";

export interface UiItem {
  index: number;
  kind: string;
  selectable: boolean;
  danger: boolean;
  label: string;
  value: string;
  detail: string;
  tag: string;
}

export interface UiModal {
  kind: "dropdown" | "dialog" | "detail";
  title: string;
  text: string;
  sel: number;
  current: number;
  danger: boolean;
  lines: number;
  options: string[];
}

export interface UiState {
  /** the host request this state was written for */
  req: string;
  seq: number;
  pid: number;
  app: string;
  /** the app has the screen (false once it closed; alive says whether its process still runs) */
  open: boolean;
  alive: boolean;
  keys: number;
  dropped: number;
  view: "pane" | "message" | "none";
  focus: "rail" | "content";
  page: boolean;
  tab: number;
  rail: { label: string; value: string }[];
  title: string;
  /** a message's text */
  text: string;
  note: string;
  noteFailed: boolean;
  status: string;
  hint: string;
  sel: number;
  items: UiItem[];
  modal: UiModal | null;
  /** the rail's tab, then the page's title when a page is open: "Mods/Background" */
  path: string[];
}

export function parseUiState(text: string, alive = true): UiState | null {
  const s: UiState = {
    req: "", seq: 0, pid: 0, app: "", open: false, alive, keys: 0, dropped: 0, view: "none", focus: "rail", page: false, tab: 0,
    rail: [], title: "", text: "", note: "", noteFailed: false, status: "", hint: "", sel: -1, items: [], modal: null, path: [],
  };
  let seen = false;
  for (const line of text.split("\n")) {
    const f = line.split("\t");
    const n = (i: number) => Number(f[i] ?? 0) || 0;
    switch (f[0]) {
      case "tgui": seen = true; break;
      case "req": s.req = f[1] ?? ""; break;
      case "seq": s.seq = n(1); break;
      case "pid": s.pid = n(1); break;
      case "app": s.app = f[1] ?? ""; break;
      case "open": s.open = f[1] === "1"; break;
      case "keys": s.keys = n(1); break;
      case "dropped": s.dropped = n(1); break;
      case "view": s.view = f[1] === "pane" || f[1] === "message" ? f[1] : "none"; break;
      case "focus": s.focus = f[1] === "content" ? "content" : "rail"; break;
      case "page": s.page = f[1] === "1"; break;
      case "tab": s.tab = n(1); break;
      case "rail": s.rail[n(1)] = { label: f[2] ?? "", value: f[3] ?? "" }; break;
      case "title": s.title = f[1] ?? ""; break;
      case "text": s.text = f[1] ?? ""; break;
      case "note": s.note = f[1] ?? ""; s.noteFailed = f[2] === "1"; break;
      case "status": s.status = f[1] ?? ""; break;
      case "hint": s.hint = f[1] ?? ""; break;
      case "sel": s.sel = n(1); break;
      case "item":
        s.items.push({ index: n(1), kind: f[2] ?? "", selectable: (f[3] ?? "").includes("s"), danger: (f[3] ?? "").includes("d"),
          label: f[4] ?? "", value: f[5] ?? "", detail: f[6] ?? "", tag: f[7] ?? "" });
        break;
      case "modal":
        s.modal = { kind: f[1] === "dialog" || f[1] === "detail" ? f[1] : "dropdown", title: "", text: "", sel: 0, current: -1, danger: false, lines: 0, options: [] };
        break;
      case "mtitle": if (s.modal) s.modal.title = f[1] ?? ""; break;
      case "mtext": if (s.modal) s.modal.text = f[1] ?? ""; break;
      case "msel": if (s.modal) s.modal.sel = n(1); break;
      case "mcurrent": if (s.modal) s.modal.current = n(1); break;
      case "mdanger": if (s.modal) s.modal.danger = f[1] === "1"; break;
      case "mlines": if (s.modal) s.modal.lines = n(1); break;
      case "option": if (s.modal) s.modal.options[n(1)] = f[2] ?? ""; break;
    }
  }
  if (!seen) return null;
  if (s.view === "pane") s.path = [s.rail[s.tab]?.label ?? "", ...(s.page ? [s.title] : [])];
  else if (s.view === "message") s.path = [s.title];
  return s;
}

/** The state in a few lines, for people and failure messages. */
export function describeUi(s: UiState | null): string {
  if (!s) return "no app has the screen (no UI state: is the session running a build with tg ui support?)";
  if (!s.open || !s.alive) return `${s.app || "the app"} is closed`;
  if (s.view === "message") return `${s.app}: message "${s.title}"${s.text ? `: ${s.text}` : ""}`;
  const L = [`${s.app}: ${s.path.join(" / ")}  (focus ${s.focus}${s.note ? `, note "${s.note}"${s.noteFailed ? " failed" : ""}` : ""})`];
  if (s.focus === "rail") L.push(...s.rail.map((r, i) => `${i === s.tab ? ">" : " "} [${r.label}]${r.value ? ` ${r.value}` : ""}`));
  for (const it of s.items) {
    const mark = s.focus === "content" && it.index === s.sel ? ">" : " ";
    const val = it.value ? ` = ${it.value}` : "";
    const flags = `${it.danger ? " !danger" : ""}${it.tag ? ` (${it.tag})` : ""}`;
    L.push(`${mark} ${it.selectable ? "" : "  · "}${it.label}${val}${flags}${it.selectable ? `  [${it.kind}]` : ""}`);
  }
  if (s.modal) {
    const m = s.modal;
    L.push(`modal ${m.kind}: ${m.title}${m.text ? ` — ${m.text}` : ""}${m.danger ? " !danger" : ""}`);
    m.options.forEach((o, i) => L.push(`  ${i === m.sel ? ">" : " "} ${o}${i === m.current ? " (current)" : ""}`));
  }
  return L.join("\n");
}

// ---- predicates: space-separated terms, all must hold -------------------------------------------
// open | closed | modal | nomodal | key=value | key~substring | key!=value
// keys: path title note focus app view modal (its kind) sel (the selected row's label)
// row:<label> (that row's value) option (the modal's selected option) rail (the rail's tab)

/** Command-line terms: each argument is one term, unless it carries quotes ('path="A/B c" row:X=1'). */
export const predicateArgs = (args: string[]): string[] => args.flatMap((a) => (/["']/.test(a) ? tokenize(a) : [a]));

export function tokenize(line: string): string[] {
  const out: string[] = [];
  let cur = "", q = "", any = false;
  for (const ch of line) {
    if (q) { if (ch === q) q = ""; else cur += ch; continue; }
    if (ch === '"' || ch === "'") { q = ch; any = true; continue; }
    if (/\s/.test(ch)) { if (cur || any) out.push(cur); cur = ""; any = false; continue; }
    cur += ch;
  }
  if (q) throw new Error(`unterminated quote in: ${line}`);
  if (cur || any) out.push(cur);
  return out;
}

const norm = (s: string) => s.trim().toLowerCase();

function field(s: UiState, key: string): string | undefined {
  if (key.startsWith("row:")) return findRow(s, key.slice(4), false)?.value;
  switch (key) {
    case "path": return s.path.join("/");
    case "title": return s.title;
    case "note": return s.note;
    case "focus": return s.focus;
    case "app": return s.app;
    case "view": return s.view;
    case "modal": return s.modal?.kind ?? "none";
    case "sel": return s.focus === "content" ? s.items.find((i) => i.index === s.sel)?.label ?? "" : "";
    case "option": return s.modal?.options[s.modal.sel] ?? "";
    case "rail": return s.rail[s.tab]?.label ?? "";
  }
  throw new Error(`unknown state key "${key}" (path title note focus app view modal sel option rail row:<label>)`);
}

/** Why the predicate does not hold, or null when it does. */
export function checkUi(s: UiState | null, pred: string | string[]): string | null {
  const terms = Array.isArray(pred) ? pred : tokenize(pred);
  if (!terms.length) throw new Error("empty predicate");
  const fails: string[] = [];
  for (const t of terms) {
    const open = !!s && s.open && s.alive;
    if (t === "open" || t === "closed") { if ((t === "open") !== open) fails.push(`${t}: the app is ${open ? "open" : "closed"}`); continue; }
    if (t === "modal" || t === "nomodal") { if ((t === "modal") !== !!s?.modal) fails.push(`${t}: ${s?.modal ? `a ${s.modal.kind} is open` : "no modal"}`); continue; }
    const m = /^(row:.+?|[a-z]+)(!=|=|~)(.*)$/.exec(t);
    if (!m) throw new Error(`not a predicate term: ${t} (open, closed, modal, nomodal, key=value, key~text, key!=value)`);
    const [, key, op, want] = m;
    if (!s || !open) { fails.push(`${t}: the app is closed`); continue; }
    const got = field(s, key);
    const eq = got !== undefined && (key === "path" ? norm(got) === norm(want) : valueMatches(got, want));
    const ok = op === "=" ? eq : op === "!=" ? !eq : got !== undefined && norm(got).includes(norm(want));
    if (!ok) fails.push(`${key} is ${got === undefined ? "(no such row)" : JSON.stringify(got)}`);
  }
  return fails.length ? fails.join("; ") : null;
}

// ---- matching rows, values ------------------------------------------------------------------------

/** "#3" is the row at index 3; else the label, case-insensitively, exact before a unique substring. */
export function findRow(s: UiState, name: string, selectableOnly = true): UiItem | undefined {
  const rows = s.items.filter((i) => !selectableOnly || i.selectable);
  const idx = /^#(\d+)$/.exec(name);
  if (idx) return rows.find((i) => i.index === Number(idx[1]));
  const n = norm(name);
  const exact = rows.filter((i) => norm(i.label) === n);
  if (exact.length) return exact[0];
  const part = rows.filter((i) => norm(i.label).includes(n));
  return part.length === 1 ? part[0] : undefined;
}

function findIndex(labels: string[], name: string): number {
  const idx = /^#(\d+)$/.exec(name);
  if (idx) return Number(idx[1]) < labels.length ? Number(idx[1]) : -1;
  const n = norm(name);
  const exact = labels.findIndex((l) => norm(l) === n);
  if (exact >= 0) return exact;
  const part = labels.map((l, i) => [l, i] as const).filter(([l]) => norm(l).includes(n));
  return part.length === 1 ? part[0][1] : -1;
}

const BOOL: Record<string, string> = { on: "1", off: "0", true: "1", false: "0", yes: "1", no: "0", "1": "1", "0": "0" };

/** A shown value against a wanted one: toggles by on/off/1/0, numbers ignoring a unit ("40" is "40%"). */
export function valueMatches(got: string, want: string): boolean {
  if (norm(got) === norm(want)) return true;
  if (BOOL[norm(got)] !== undefined && BOOL[norm(want)] !== undefined) return BOOL[norm(got)] === BOOL[norm(want)];
  const g = /^\s*(-?\d+(?:\.\d+)?)/.exec(got), w = /^\s*(-?\d+(?:\.\d+)?)\s*%?\s*$/.exec(want);
  return !!g && !!w && Number(g[1]) === Number(w[1]);
}

// ---- transport -------------------------------------------------------------------------------------

export interface UiTransport {
  /** The state, once the app answered this host's request; null when no app of ours answers. */
  read(): Promise<UiState | null>;
  /** Press keys in order. Each waits until the app handled it (its key count moved), the app closed or
   *  `timeoutMs` ran out; a key the app dropped (the 400 ms after it opened) counts as not handled. */
  press(keys: KeyName[], expect: { pid: number; keys: number; dropped: number }, timeoutMs?: number): Promise<PressResult>;
  /** Start the console (or another app) as a tap in the menu does. */
  launch(app: string): Promise<void>;
  /** Withdraw the request: the apps stop writing their state. */
  end(): Promise<void>;
}

export interface PressResult {
  /** how many keys were handled (the last one may have closed the app) */
  done: number;
  /** why it stopped early; moved: the app had taken a key that was not ours, so the state the keys
   *  were chosen for is gone; lost: the connection dropped and the count was read back afterwards */
  stop?: "closed" | "timeout" | "dropped" | "moved" | "lost";
  state: UiState | null;
}

const STATE = devPath("run", device.files.ui_state);
const REQ = devPath("run", device.files.ui_state_req);
const T = "\t";

/** Shell functions over the state file: `st` reads req, keys, open, pid, dropped; the request is
 *  written when it is not this host's and touched, which keeps it fresh (limits.ui_state_req_s). */
function prelude(token: string, file: string, req: string): string[] {
  return [
    `F=${shq(file)}; R=${shq(req)}`,
    `[ "$(cat "$R" 2>/dev/null)" = ${shq(token)} ] || printf '%s\\n' ${shq(token)} > "$R"; touch "$R"`,
    `st() { q=; k=-1; o=0; p=0; d=0; while IFS='${T}' read -r a b r; do case "$a" in req) q=$b;; keys) k=$b;; open) o=$b;; pid) p=$b;; dropped) d=$b;; esac; done < "$F"; } 2>/dev/null`,
  ];
}

const TAIL = [`echo "@@state"`, `cat "$F" 2>/dev/null`, `st; [ "$p" != 0 ] && [ -d /proc/$p ] && echo "@@alive"`, "true"];

/** Wait (20 ms polls) until the app wrote its state for this request; give up after 0.4 s when no
 *  live app of ours is known, else after 1.5 s. */
const answered = (token: string) =>
  `n=0; while :; do st; [ "$q" = ${shq(token)} ] && break; n=$((n+1)); [ $n -ge 75 ] && break; ` +
  `if [ $n -ge 20 ]; then { [ "$p" = 0 ] || [ ! -d /proc/$p ]; } && break; fi; sleep 0.02; done`;

/** The shell side of `read`. */
export function readScript(token: string, file = STATE, req = REQ): string {
  return [...prelude(token, file, req), answered(token), ...TAIL].join("\n");
}

/** The shell side of `press`: after each key, poll the state file (20 ms) until the app's key count
 *  reaches the next value; stop before the next key once the app closed, so keys never reach the UI
 *  underneath, and before any key when the count is not the expected one (someone on the buttons, or
 *  an earlier press still running): the row the key was meant for may no longer be selected. A state
 *  not yet written for this request (a renewed token) counts as no app answering.
 *  Exit code: 0 all handled, 3 closed, 4 timeout, 5 dropped, 6 moved; "done N" says how far. */
export function pressScript(keys: KeyName[], e: { pid: number; keys: number; dropped: number }, timeoutMs: number, token: string, file = STATE, req = REQ): string {
  const polls = Math.max(1, Math.ceil(timeoutMs / 20));
  const lines = [
    ...prelude(token, file, req),
    `ack() { n=0; while :; do st; if [ "$p" != ${e.pid} ] || [ "$o" != 1 ] || [ ! -d /proc/$p ]; then return 3; fi; ` +
      `[ "$k" = $1 ] && return 0; [ "$k" -gt $1 ] && return 6; [ "$d" -gt $2 ] && return 5; n=$((n+1)); [ $n -gt ${polls} ] && return 4; sleep 0.02; done; }`,
    answered(token),
    `done=0; rc=0; [ "$q" = ${shq(token)} ] || rc=3`,
  ];
  keys.forEach((key, i) => {
    lines.push(`if [ $rc = 0 ]; then st; if [ "$p" != ${e.pid} ] || [ "$o" != 1 ] || [ ! -d /proc/$p ]; then rc=3; elif [ "$k" != ${e.keys + i} ]; then rc=6; ` +
      `else ${keyScript(key)}; ack ${e.keys + i + 1} ${e.dropped}; rc=$?; case $rc in 0|3) done=$((done+1));; esac; fi; fi`);
  });
  lines.push(`echo "done $done $rc"`, ...TAIL);
  return lines.join("\n");
}

/** The state after "@@state"; one written for another request (an older host) is no answer. */
export function parseRead(out: string, token: string): UiState | null {
  const i = out.indexOf("@@state\n");
  const body = i >= 0 ? out.slice(i + 8) : out;
  const alive = body.includes("\n@@alive");
  const s = parseUiState(body.replace(/\n?@@alive\s*$/, ""), alive);
  return s && s.req === token ? s : null;
}

const newToken = () => `host-${crypto.randomUUID().slice(0, 13)}`;

/** Over a shell. Every call survives the goggles re-enumerating on USB (retrying); a press whose answer
 *  was lost reads the key count back and is never sent again. */
export function deviceTransport(dev: Device, token = newToken()): UiTransport {
  // the apps stop writing once the request is older than ui_state_req_s but keep the file: after a
  // long gap a new token, so that old file is no answer
  let last = 0;
  const renew = () => {
    const now = Date.now();
    if (last && now - last > device.limits.ui_state_req_s * 500) token = newToken();
    last = now;
  };
  // no exit code: the answer was cut off (a USB drop), both scripts end in `true`
  const sh = async (cmd: string) => {
    const r = await dev.sh(cmd);
    if (r.code !== 0) throw new Error(`connection lost (exit ${r.code})`);
    return r.out;
  };
  const readOnce = async () => parseRead(await sh(readScript(token)), token);
  return {
    read: () => { renew(); return retrying(dev, readOnce, 4); },
    async press(keys, e, timeoutMs = 3000) {
      renew();
      let out: string;
      try {
        out = await sh(pressScript(keys, e, timeoutMs, token));
      } catch {
        // the count is ambiguous (the app may not have published yet, a person's key may be in it)
        await dev.reconnect?.().catch(() => {});
        const s = await retrying(dev, readOnce, 4);
        const n = s && s.pid === e.pid ? s.keys - e.keys : 0;
        const done = Math.min(keys.length, Math.max(0, n));
        return { done, stop: n === keys.length ? undefined : n > keys.length ? "moved" : "lost", state: s };
      }
      const m = /done (\d+) (\d+)/.exec(out);
      const done = m ? Number(m[1]) : 0, rc = m ? Number(m[2]) : 4;
      return { done, stop: rc === 3 ? "closed" : rc === 4 ? "timeout" : rc === 5 ? "dropped" : rc === 6 ? "moved" : undefined, state: parseRead(out, token) };
    },
    launch: (app) => retrying(dev, () => launchApp(dev, app), 4),
    async end() {
      await retrying(dev, () => dev.sh(`[ "$(cat ${shq(REQ)} 2>/dev/null)" = ${shq(token)} ] && rm -f ${shq(REQ)} ${shq(STATE)}; true`), 2).catch(() => {});
    },
  };
}

// ---- the driver --------------------------------------------------------------------------------------

export class UiError extends Error {
  readonly state: UiState | null;
  constructor(message: string, state: UiState | null) { super(message); this.state = state; }
}

export interface DriverOptions {
  /** rows (or dialog buttons) OK may be pressed on although marked dangerous, by label */
  allow?: string[];
  /** the app `open` starts */
  app?: string;
  log?: (s: string) => void;
}

const CONSOLE = "core.settings";

export class UiDriver {
  state: UiState | null = null;
  readonly t: UiTransport;
  readonly opt: DriverOptions;
  constructor(t: UiTransport, opt: DriverOptions = {}) { this.t = t; this.opt = opt; }

  private fail(msg: string): never { throw new UiError(`${msg}\n${describeUi(this.state)}`, this.state); }

  async read(): Promise<UiState | null> { return (this.state = await this.t.read()); }

  /** Withdraw the request (the apps stop writing their state); call when done driving. */
  async end(): Promise<void> { await this.t.end(); }

  private isOpen(s = this.state): boolean { return !!s && s.open && s.alive; }

  /** The console, opened when it is not. */
  async open(timeoutMs = 4000): Promise<UiState> {
    const s = await this.read();
    if (s && this.isOpen(s)) return s;
    const before = s ? `${s.pid}:${s.seq}` : "";
    await this.t.launch(this.opt.app ?? CONSOLE);
    const end = Date.now() + timeoutMs;
    while (Date.now() < end) {
      await sleep(60);
      const n = await this.read();
      if (n && this.isOpen(n) && `${n.pid}:${n.seq}` !== before && n.view === "pane") return n;
    }
    this.fail(`${this.opt.app ?? CONSOLE} did not open within ${timeoutMs} ms`);
  }

  private guard(keys: KeyName[], s: UiState) {
    if (!keys.some((k) => k === "OK" || k === "RIGHT")) return;
    const allowed = (l: string) => (this.opt.allow ?? []).some((a) => norm(a) === norm(l));
    if (s.modal?.kind === "dialog" && s.modal.danger && s.modal.sel === 0 && keys[0] === "OK" && !allowed(s.modal.options[0]) && !allowed(s.modal.title))
      this.fail(`refused: OK would confirm "${s.modal.title}" (${s.modal.options[0]}), marked dangerous; pass --allow="${s.modal.options[0]}" to confirm`);
    if (s.focus === "content" && !s.modal) {
      const row = s.items.find((i) => i.index === s.sel);
      if (row?.danger && !allowed(row.label)) this.fail(`refused: "${row.label}" is marked dangerous; pass --allow="${row.label}" to press it`);
    }
  }

  /** Press keys, each acknowledged by the app before the next goes. */
  async press(keys: KeyName[], opts: { guard?: boolean } = {}): Promise<UiState | null> {
    // OK and Right are checked against the row they land on: each starts a batch of its own
    const cut = keys.findIndex((k, i) => i > 0 && (k === "OK" || k === "RIGHT"));
    if (opts.guard !== false && cut > 0) {
      await this.pressBatch(keys.slice(0, cut), opts);
      return this.press(keys.slice(cut), opts);
    }
    return this.pressBatch(keys, opts);
  }

  private async pressBatch(keys: KeyName[], opts: { guard?: boolean }): Promise<UiState | null> {
    let s = this.state && this.isOpen(this.state) ? this.state : await this.read();
    if (!s || !this.isOpen(s)) this.fail(`not pressing ${keys.join(" ")}: no app of ours has the screen (keys would reach DJI's UI); open the console first (tg ui open)`);
    let rest = [...keys];
    for (let tries = 0; rest.length && tries < 4; tries++) {
      if (opts.guard !== false) this.guard(rest, s);
      const r = await this.t.press(rest, { pid: s.pid, keys: s.keys, dropped: s.dropped });
      this.state = r.state;
      this.opt.log?.(`  ${rest.slice(0, r.done).join(" ") || "(none)"}${r.stop ? ` [${r.stop}]` : ""}`);
      if (r.stop === "lost")
        this.fail(`connection lost during ${rest.join(" ")}; ${r.done} of ${rest.length} handled per the read-back, not pressing again`);
      rest = rest.slice(r.done);
      // also when all keys were counted: one of them was not ours, so one of ours may not have landed
      if (r.stop === "moved")
        this.fail(`${rest.length ? `not pressing ${rest.join(" ")}` : "stopping"}: the app took a key that tg ui did not press (someone on the buttons?)`);
      if (!rest.length) return this.state;
      if (r.stop === "closed") {
        if (!this.isOpen(r.state)) this.fail(`the app closed before ${rest.join(" ")}`);
      } else if (r.stop === "timeout") this.fail(`the app did not handle ${rest[0]} within the timeout`);
      if (r.stop === "dropped") await sleep(150);
      if (!r.state) this.fail(`no state after ${rest.join(" ")}`);
      s = r.state!;
    }
    this.fail(`keys not handled: ${rest.join(" ")}`);
  }

  private need(): UiState {
    if (!this.state || !this.isOpen(this.state)) this.fail("no app of ours has the screen (tg ui open)");
    return this.state;
  }

  /** Close whatever modal is open, leave a page (applying its edits, as Back does) and return to the rail. */
  async toRail(): Promise<UiState> {
    for (let i = 0; i < 6; i++) {
      const s = this.need();
      if (s.view === "pane" && s.focus === "rail" && !s.modal && !s.page) return s;
      if (s.view !== "pane") this.fail("the app shows a message, not a pane");
      await this.press(["BACK"], { guard: false });
    }
    this.fail("could not get back to the rail");
  }

  async back(): Promise<UiState | null> {
    const s = this.need();
    if (s.view === "pane" && s.focus === "rail" && !s.modal && !s.page) this.fail("on the rail Back closes the console: use close");
    return this.press(["BACK"], { guard: false });
  }

  async close(): Promise<UiState | null> {
    const s = await this.read();
    if (!this.isOpen(s)) return s;
    await this.toRail();
    await this.press(["BACK"], { guard: false });
    for (let i = 0; i < 50 && this.isOpen(this.state); i++) { await sleep(60); await this.read(); }
    if (this.isOpen(this.state)) this.fail("the console did not close");
    return this.state;
  }

  /** Move the rail to `name` (label or #index). */
  async tab(name: string): Promise<UiState> {
    let s = await this.toRail();
    const to = findIndex(s.rail.map((r) => r.label), name);
    if (to < 0) this.fail(`no tab "${name}" (tabs: ${s.rail.map((r) => r.label).join(", ")})`);
    if (to !== s.tab) await this.press(Array(Math.abs(to - s.tab)).fill(to > s.tab ? "DOWN" : "UP"), { guard: false });
    s = this.need();
    if (s.tab !== to) this.fail(`the rail did not reach "${s.rail[to].label}"`);
    return s;
  }

  /** Put the selection on a row of the content (or an option of an open dropdown or dialog). */
  async select(name: string): Promise<UiState> {
    let s = this.need();
    if (s.modal && s.modal.kind !== "detail") {
      const m = s.modal, to = findIndex(m.options, name);
      if (to < 0) this.fail(`no option "${name}" (options: ${m.options.join(", ")})`);
      if (to !== m.sel) {
        const dk: KeyName[] = m.kind === "dialog" ? [to > m.sel ? "RIGHT" : "LEFT"] : Array(Math.abs(to - m.sel)).fill(to > m.sel ? "DOWN" : "UP");
        await this.press(dk, { guard: false });
      }
      s = this.need();
      if (s.modal?.sel !== to) this.fail(`option "${m.options[to]}" not selected`);
      return s;
    }
    const target = findRow(s, name);
    if (!target) this.fail(`no selectable row "${name}"`);
    if (s.focus === "rail") {
      await this.press(["RIGHT"], { guard: false });
      s = this.need();
      if (s.focus !== "content") this.fail("could not enter the content");
    }
    for (let round = 0; round < 6; round++) {
      s = this.need();
      const t = findRow(s, target.label) ?? findRow(s, `#${target.index}`);
      if (!t) this.fail(`row "${target.label}" went away`);
      if (s.sel === t.index) return s;
      const keys = planMove(s, t.index);
      if (!keys.length) break;
      await this.press(keys, { guard: false });
    }
    this.fail(`could not select "${target.label}"`);
  }

  /** OK, refused on a row or dialog button marked dangerous unless allowed. */
  async ok(): Promise<UiState | null> { return this.press(["OK"]); }

  /** Navigate by labels: "Mods/Background" is the Mods tab, then OK on the row "Background". */
  async go(path: string): Promise<UiState> {
    const segs = path.split("/").map((p) => p.trim()).filter(Boolean);
    if (!segs.length) this.fail("empty path");
    let s = this.state && this.isOpen(this.state) ? this.state : await this.open();
    const here = s.view === "pane" && !s.modal ? s.path : [];
    const prefix = here.length <= segs.length && here.every((h, i) => norm(h) === norm(segs[i]));
    if (prefix && here.length === segs.length) return s;
    if (!prefix || !here.length) s = await this.tab(segs[0]);
    for (let i = this.need().path.length; i < segs.length; i++) {
      s = await this.select(segs[i]);
      const before = s.path.join("/");
      const r = await this.ok();
      if (!this.isOpen(r)) {
        if (i === segs.length - 1) return r as UiState;
        this.fail(`"${segs[i]}" closed the console`);
      }
      s = this.need();
      if (s.modal) {
        if (i === segs.length - 1) return s;
        this.fail(`"${segs[i]}" opened a ${s.modal.kind}, not a page`);
      }
      if (s.path.join("/") === before) this.fail(`OK on "${segs[i]}" did not open a page`);
    }
    return this.need();
  }

  /** Change a row to `value`: toggles, choices (cycled), sliders (stepped), pickers (through their list). */
  async set(name: string, value: string): Promise<UiState> {
    let s = await this.select(name);
    const row = () => this.state!.items.find((i) => i.index === this.state!.sel)!;
    const shown = (i: UiItem) => (i.kind === "filter" ? i.label : i.value);   // a pill shows its choice as its label
    let r = row();
    if (valueMatches(shown(r), value)) return s;
    const label = r.label;
    switch (r.kind) {
      case "toggle":
        if (BOOL[norm(value)] === undefined) this.fail(`"${label}" is a toggle: on or off`);
        await this.press(["OK"]);
        break;
      case "choice": {
        const seen = [r.value];
        for (let i = 0; i < 16 && !valueMatches(row().value, value); i++) {
          await this.press(["RIGHT"]);
          if (row().value === seen[0]) this.fail(`"${label}" has no option "${value}" (options: ${seen.join(", ")})`);
          seen.push(row().value);
        }
        break;
      }
      case "slider": {
        const want = parseFloat(value);
        if (Number.isNaN(want)) this.fail(`"${label}" is a slider: give a number`);
        for (let i = 0; i < 4 && !valueMatches(row().value, value); i++) {
          const cur = parseFloat(row().value);
          const dir: KeyName = want > cur ? "RIGHT" : "LEFT";
          await this.press([dir]);
          const step = Math.abs(parseFloat(row().value) - cur);
          if (!step) this.fail(`"${label}" stops at ${row().value}`);
          const ratio = Math.abs(want - parseFloat(row().value)) / step;
          if (Math.abs(ratio - Math.round(ratio)) > 1e-6) this.fail(`"${label}" moves in steps of ${step}: ${value} is not one of them`);
          const more = Math.round(ratio);
          if (more > 0) await this.press(Array(Math.min(more, 200)).fill(dir));
        }
        break;
      }
      case "picker":
      case "filter": {
        await this.press(["OK"]);
        if (this.state?.modal?.kind !== "dropdown") this.fail(`"${label}" did not open its list`);
        await this.select(value);
        await this.press(["OK"]);
        break;
      }
      default:
        this.fail(`"${label}" is a ${r.kind}, not a value to set`);
    }
    s = this.need();
    r = row();
    if (!valueMatches(shown(r), value)) this.fail(`"${label}" is ${shown(r)}, not ${value}`);
    return s;
  }

  async wait(pred: string | string[], timeoutMs = 5000): Promise<UiState | null> {
    const end = Date.now() + timeoutMs;
    for (;;) {
      const s = await this.read();
      const why = checkUi(s, pred);
      if (!why) return s;
      if (Date.now() >= end) this.fail(`timed out after ${timeoutMs} ms waiting for ${[pred].flat().join(" ")}: ${why}`);
      await sleep(50);
    }
  }

  async expect(pred: string | string[]): Promise<UiState | null> {
    const s = await this.read();
    const why = checkUi(s, pred);
    if (why) this.fail(`expected ${[pred].flat().join(" ")}: ${why}`);
    return s;
  }
}

/** Keys that move the content's selection from s.sel to row `to`; the Logs filter pills are a row of
 *  their own (Left/Right among them, Down to the lines, Up back to the pill last used), and so are
 *  Home's cards (entered at the first: select() plans again from there). */
export function planMove(s: UiState, to: number): KeyName[] {
  const rows = s.items.filter((i) => i.selectable);
  const pill = (i: number) => s.items.find((x) => x.index === i)?.kind === "filter";
  let cur = s.sel;
  if (pill(cur) && pill(to)) {
    const pills = rows.filter((r) => r.kind === "filter").map((r) => r.index);
    const d = pills.indexOf(to) - pills.indexOf(cur);
    return Array(Math.abs(d)).fill(d > 0 ? "RIGHT" : "LEFT");
  }
  const cards = rows.filter((r) => r.kind === "hero").map((r) => r.index);
  if (cards.includes(cur) && cards.includes(to)) {
    const d = cards.indexOf(to) - cards.indexOf(cur);
    return Array(Math.abs(d)).fill(d > 0 ? "RIGHT" : "LEFT");
  }
  if (cards.includes(cur)) cur = cards[0];
  if (cards.includes(to)) to = cards[0];
  const lines = rows.filter((r) => r.kind !== "filter" && !cards.slice(1).includes(r.index)).map((r) => r.index);
  if (pill(cur)) return Array(lines.indexOf(to) + 1).fill("DOWN");
  if (pill(to)) return Array(lines.indexOf(cur) + 1).fill("UP");
  const d = lines.indexOf(to) - lines.indexOf(cur);
  return Array(Math.abs(d)).fill(d > 0 ? "DOWN" : "UP");
}

// ---- scripts ---------------------------------------------------------------------------------------

export interface StepResult { line: number; cmd: string; ms: number; ok: boolean; error?: string }

/** One command of `tg ui` (also a line of a script). Returns what to print. */
export async function runUiCommand(d: UiDriver, argv: string[], extra: { snap?: (file: string) => Promise<void> } = {}): Promise<string> {
  const [cmd, ...rest] = argv;
  const arg = rest.join(" ");
  const need = (what: string) => { if (!rest.length) throw new Error(`usage: ${cmd} <${what}>`); };
  const timeout = (def: number) => {
    const m = rest.findIndex((r) => r.startsWith("--timeout="));
    if (m < 0) return def;
    const v = Number(rest.splice(m, 1)[0].slice(10));
    return Number.isFinite(v) ? v : def;
  };
  if (!d.state && cmd !== "state" && cmd !== "open") await d.read();
  switch (cmd) {
    case "state": return describeUi(await d.read());
    case "open": return describeUi(await d.open());
    case "close": await d.close(); return "closed";
    case "back": return describeUi(await d.back());
    case "home": return describeUi(await d.tab("#0"));
    case "tab": need("tab"); return describeUi(await d.tab(arg));
    case "go": need("path"); return describeUi(await d.go(arg));
    case "select": need("row"); return describeUi(await d.select(arg));
    case "ok": return describeUi(await d.ok());
    case "set": {
      if (rest.length < 2) throw new Error("usage: set <row> <value>");
      return describeUi(await d.set(rest.slice(0, -1).join(" "), rest[rest.length - 1]));
    }
    case "press": {
      const keys = rest.map((k) => k.toUpperCase());
      const bad = keys.filter((k) => !(k in device.keys));
      if (!keys.length || bad.length) throw new Error(`usage: press <KEY>... (${Object.keys(device.keys).join(", ")})`);
      return describeUi(await d.press(keys as KeyName[]));
    }
    case "wait": { const t = timeout(5000); need("predicate"); await d.wait(rest, t); return `ok: ${rest.join(" ")}`; }
    case "expect": need("predicate"); await d.expect(rest); return `ok: ${arg}`;
    case "snap":
      if (!extra.snap) throw new Error("snap is not available here");
      need("file.png");
      await extra.snap(rest[0]);
      return rest[0];
    case "sleep": need("ms"); await sleep(Number(rest[0])); return `slept ${rest[0]} ms`;
  }
  throw new Error(`unknown ui command "${cmd}" (${UI_COMMANDS})`);
}

export const UI_COMMANDS = "state open close back home tab go select ok set press wait expect snap sleep";

/** A script: one command per line, # comments; stops at the first failure. */
export async function runUiScript(d: UiDriver, text: string, log: (s: string) => void, extra: { snap?: (file: string) => Promise<void> } = {}): Promise<StepResult[]> {
  const out: StepResult[] = [];
  const lines = text.split("\n");
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i].trim();
    if (!line || line.startsWith("#")) continue;
    const t0 = Date.now();
    try {
      const argv = tokenize(line);
      if (argv[0] === "run") throw new Error("scripts do not nest");
      await runUiCommand(d, argv, extra);
      out.push({ line: i + 1, cmd: line, ms: Date.now() - t0, ok: true });
      log(`${String(i + 1).padStart(3)} ok   ${String(Date.now() - t0).padStart(5)} ms  ${line}`);
    } catch (e) {
      const error = (e as Error).message;
      out.push({ line: i + 1, cmd: line, ms: Date.now() - t0, ok: false, error });
      log(`${String(i + 1).padStart(3)} FAIL ${String(Date.now() - t0).padStart(5)} ms  ${line}\n${error}`);
      break;
    }
  }
  return out;
}
