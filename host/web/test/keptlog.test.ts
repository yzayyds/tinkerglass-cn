// The page's own log kept in sessionStorage across a reload (lib/keptlog.ts): bounded, and a
// broken or missing store gives an empty log instead of an error.
import assert from "node:assert/strict";
import { test } from "node:test";
import { LINES, keepLog, keptLog, maskDeviceLabel, stamped } from "../src/lib/keptlog.ts";

test("the page's log survives a reload, only its last lines, and a broken store is no log", () => {
  const m = new Map<string, string>();
  const store = { getItem: (k: string) => m.get(k) ?? null, setItem: (k: string, v: string) => void m.set(k, v) };
  assert.deepEqual(keptLog(store), []);
  keepLog(Array.from({ length: LINES + 50 }, (_, i) => `line ${i}`), store);
  const kept = keptLog(store);
  assert.equal(kept.length, LINES);
  assert.equal(kept[0], "line 50");
  assert.equal(kept.at(-1), `line ${LINES + 49}`);
  m.set("tg.log", "{not json");
  assert.deepEqual(keptLog(store), []);
  assert.deepEqual(keptLog(undefined), []);
  keepLog(["x"], { setItem: () => { throw new Error("quota"); } });
});

test("a browser that denies sessionStorage (its getter throws) gives an empty log", () => {
  Object.defineProperty(globalThis, "sessionStorage", { configurable: true, get() { throw new Error("SecurityError"); } });
  try {
    assert.deepEqual(keptLog(), []);
    keepLog(["x"]);
  } finally { delete (globalThis as { sessionStorage?: unknown }).sessionStorage; }
});

test("device labels stay out of storage and older saved labels are masked on reload", () => {
  const lines = ["connected (USB test-device)", "connected (USB multi\nline)", "ready"];
  let saved = JSON.stringify(lines);
  const store = { getItem: () => saved, setItem: (_: string, value: string) => { saved = value; } };
  const expected = ["connected (goggles)", "connected (goggles)", "ready"];
  assert.deepEqual(keptLog(store), expected);
  keepLog(lines, store);
  assert.deepEqual(JSON.parse(saved), expected);
  assert.equal(lines[0], "connected (USB test-device)");
});

test("the next snapshot recovers a failed write without mixing tab histories", () => {
  let saved = "[]";
  const tab = { getItem: () => saved, setItem: (_: string, value: string) => { saved = value; } };
  keepLog(["A"], tab);
  keepLog(["A", "B"], { setItem: () => { throw new Error("quota"); } });
  assert.deepEqual(keptLog(tab), ["A"]);
  keepLog(["A", "B", "C"], tab);
  assert.deepEqual(keptLog(tab), ["A", "B", "C"]);
  assert.deepEqual(keptLog({ getItem: () => '["other"]' }), ["other"]);
});

test("a line starts with its time, and the device label is masked behind it", () => {
  const line = stamped("connected (USB test-device)", new Date(0));
  assert.equal(line, "1970-01-01T00:00:00.000Z connected (USB test-device)");
  assert.equal(maskDeviceLabel(line), "1970-01-01T00:00:00.000Z connected (goggles)");
});
