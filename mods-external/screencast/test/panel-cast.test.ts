import assert from "node:assert/strict";
import { test } from "node:test";
import { startCast, type CastOptions } from "../web/panel-cast.ts";
import { Health } from "../web/health.ts";
import { accessUnits, replayStream } from "../web/replay.ts";

const stream = Uint8Array.from([
  0, 0, 0, 1, 0x67, 0x64, 0, 0x34, 0xac,
  0, 0, 0, 1, 0x68, 0xee, 0x3c, 0, 0, 0, 1, 0x65, 0xb8, 1, 2, 3,
]);

function options(): CastOptions {
  const video = replayStream(accessUnits(stream), { fps: 60 });
  return {
    client: { stream: { open: async () => {}, send: video.send, recv: video.recv, close: video.close },
      launch: async () => ({ pid: 1 }) },
    health: new Health(false), want: { format: "h264" }, onFrame: () => {},
  };
}

test("panel cast launches the bridge, then opens the stream of the instance it launched and closes it after streaming", async () => {
  const o = options();
  const calls: string[] = [];
  const video = o.client.stream;
  o.client = {
    stream: { ...video, open: async (opts) => { calls.push(`open:${opts?.pid}`); }, close: async () => { calls.push("close"); await video.close(); } },
    launch: async (index) => { calls.push(`launch:${index}`); return { pid: 41 }; },
  };
  const cast = await startCast(o);
  assert.equal(cast.info.pixfmt, 1);
  await cast.stop();
  assert.deepEqual(calls, ["launch:0", "open:41", "close"]);
});

test("panel cast opens no stream when the launch fails", async () => {
  const o = options();
  let opened = false;
  const video = o.client.stream;
  o.client = {
    stream: { ...video, open: async () => { opened = true; } },
    launch: async () => { throw new Error("launch failed"); },
  };
  await assert.rejects(startCast(o), /launch failed/);
  assert.equal(opened, false);
  assert.equal(o.health.snapshot().state, "ended");
});

test("panel cast cancels a pending launch and opens no stream", async () => {
  const o = options();
  const controller = new AbortController();
  const calls: string[] = [];
  const video = o.client.stream;
  o.signal = controller.signal;
  o.client = {
    stream: { ...video, open: async () => { calls.push("open"); } },
    launch: async () => { calls.push("launch"); controller.abort(); return new Promise<{ pid: number }>(() => {}); },
  };
  await assert.rejects(startCast(o), /cancelled/);
  assert.deepEqual(calls, ["launch"]);
  assert.equal(o.health.snapshot().state, "ended");
});

test("panel cast cancelled as the stream opens ends without waiting for that stream's close", async () => {
  const o = options();
  const controller = new AbortController();
  let closing = false;
  o.signal = controller.signal;
  o.client = {
    stream: { ...o.client.stream, open: async () => { controller.abort(); },
      close: () => { closing = true; return Promise.reject(new Error("close failed")); } },
    launch: async () => ({ pid: 1 }),
  };
  await assert.rejects(startCast(o), (e: Error) => /cancelled/.test(e.message) && !/close failed/.test(e.message));
  assert.equal(o.health.snapshot().state, "ended");
  await new Promise((r) => setTimeout(r, 10));
  assert.equal(closing, true, "the stream that opened is closed");
});

test("panel cast given up while the stream opens ends at once, and closes the stream that opens later", async () => {
  const o = options();
  const controller = new AbortController();
  let closed = false, finishOpen!: () => void;
  o.signal = controller.signal;
  o.client = {
    stream: { ...o.client.stream, open: () => new Promise<void>((ok) => { finishOpen = ok; }), close: async () => { closed = true; } },
    launch: async () => ({ pid: 1 }),
  };
  const starting = startCast(o);
  await new Promise((r) => setTimeout(r, 10));
  controller.abort();
  const outcome = await Promise.race([starting.then(() => "started", (e: Error) => e.message),
    new Promise((r) => setTimeout(() => r("still waiting"), 500))]);
  assert.match(String(outcome), /cancelled/);
  assert.equal(o.health.snapshot().state, "ended");
  finishOpen();
  await new Promise((r) => setTimeout(r, 10));
  assert.equal(closed, true, "the stream that opened after the cancel is closed");
});
