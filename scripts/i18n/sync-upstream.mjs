#!/usr/bin/env node
// Pull the latest upstream web app into the Chinese fork. Check mode only
// reports; --merge merges when the working tree is clean. Translation strings
// the upstream adds later intentionally stay English until reviewed, and the
// browser audit lists them.
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync } from "node:fs";
import { join } from "node:path";

const root = join(import.meta.dirname, "..", "..");
const merge = process.argv.includes("--merge");
const git = (...args) => execFileSync("git", ["-C", root, ...args], { encoding: "utf8" }).trim();
const gitInherit = (...args) => spawnSync("git", ["-C", root, ...args], { stdio: "inherit" });

if (!existsSync(join(root, ".git"))) {
  throw new Error("Run this from a git checkout of the Chinese fork (it needs upstream history).");
}
const dirty = git("status", "--porcelain");
if (merge && dirty && !process.argv.includes("--allow-dirty")) {
  console.error("The working tree has changes. Commit them or pass --allow-dirty before merging upstream.");
  process.exit(2);
}

const remotes = git("remote").split(/\r?\n/).filter(Boolean);
const configured = process.env.TG_UPSTREAM_REMOTE;
const remote = configured || remotes.find((name) => /tinkerglass-org\/tinkerglass(?:\.git)?$/.test(git("remote", "get-url", name)));
if (!remote) {
  console.error("No upstream remote found. Add one: git remote add upstream https://github.com/tinkerglass-org/tinkerglass.git");
  process.exit(2);
}
if (!remotes.includes(remote)) throw new Error(`unknown upstream remote: ${remote}`);
const upstream = git("remote", "get-url", remote);
console.log(`upstream: ${remote} = ${upstream}`);
const fetched = gitInherit("fetch", "--no-tags", remote, "main");
if (fetched.status !== 0) process.exit(fetched.status ?? 1);

const head = git("rev-parse", "HEAD");
const target = git("rev-parse", `${remote}/main`);
if (head === target) {
  console.log(`already at upstream main ${target.slice(0, 12)}; no update to sync.`);
  process.exit(0);
}
const containsTarget = spawnSync("git", ["-C", root, "merge-base", "--is-ancestor", target, head]).status === 0;
if (containsTarget) {
  console.log(`this branch already contains upstream main ${target.slice(0, 12)}; no update to sync.`);
  process.exit(0);
}
const incoming = git("log", "--oneline", "--no-decorate", `HEAD..${remote}/main`);
console.log(incoming ? `upstream commits not in this fork:\n${incoming}` : "upstream points to a different commit.");
if (!merge) {
  console.log("Report only. Re-run with --merge to bring these into this branch.");
  process.exit(0);
}

const merged = gitInherit("merge", "--no-edit", `${remote}/main`);
if (merged.status !== 0) {
  console.error("The merge needs attention. Resolve the conflicts (usually in the four small overlay hooks), then run the checks and build.");
  process.exit(merged.status ?? 1);
}
console.log("Upstream merged. Next: pnpm install --frozen-lockfile && pnpm exec tsx --test host/web/test/zh-cn.test.ts && pnpm typecheck");
console.log("Then run the browser audits and the normal build. Untranslated new text falls back to English.");
