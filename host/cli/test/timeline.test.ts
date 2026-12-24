import assert from "node:assert/strict";
import { test } from "node:test";
import { TimelineWindow } from "../src/timeline.ts";

const row = (raw: string, source = "kernel", t = 0) => ({ t, source, raw, line: t + " " + raw });

test("follow uses source time across wall-clock drift and a rolling tail", () => {
  const w = new TimelineWindow();
  w.push([row("1 click"), row("2 click")]);
  assert.deepEqual(w.push([row("2 click", "kernel", 4), row("3 click")]), ["0 3 click"]);
  assert.deepEqual(w.push([row("3 click"), row("3 click")]), ["0 3 click"]);
});

test("short initial output seeds the full poll separately for each source", () => {
  const w = new TimelineWindow();
  const rows = [row("1"), row("1", "bridge"), row("2"), row("3", "bridge")];
  assert.deepEqual(w.push(rows, 1), ["0 2", "0 3"]);
  assert.deepEqual(w.push(rows), []);
  assert.deepEqual(w.push([...rows, row("2", "bridge")]), ["0 2"]);
});

test("busy sources cannot evict quiet rows and expired history is discarded", () => {
  const w = new TimelineWindow();
  const quiet = row("quiet");
  for (let i = 0; i < 1200; i++)
    assert.deepEqual(w.push([quiet, row(String(i), "bridge")]), i ? ["0 " + i] : ["0 quiet", "0 0"]);
  assert.deepEqual(w.push([quiet, row("0", "bridge")]), ["0 0"]);
});

test("a source missing from one read does not print its history again", () => {
  const w = new TimelineWindow();
  const tgd = row("a", "tgd");
  w.push([tgd, row("1"), row("2")]);
  assert.deepEqual(w.push([tgd]), []);
  assert.deepEqual(w.push([tgd]), []);
  assert.deepEqual(w.push([tgd, row("2"), row("3")]), ["0 3"]);
});

test("the initial limit takes the source's last rows, also after the clock stepped back", () => {
  const w = new TimelineWindow();
  const rows = [row("A", "tgd", 12), row("B", "tgd", 11), row("K", "kernel", 5)];
  assert.deepEqual(w.push(rows, 1), ["5 K", "11 B"]);
  assert.deepEqual(new TimelineWindow().push(rows), ["5 K", "11 B", "12 A"]);
});
