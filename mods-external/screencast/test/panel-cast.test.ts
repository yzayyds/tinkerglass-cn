import assert from "node:assert/strict";
import { test } from "node:test";
import { startCast, type CastOptions } from "../web/panel-cast.ts";
import { Health } from "../web/health.ts";
import { accessUnits, replayInterface } from "../web/replay.ts";

const stream = Uint8Array.from([
  0, 0, 0, 1, 0x67, 0x64, 0, 0x34, 0xac,
  0, 0, 0, 1, 0x68, 0xee, 0x3c, 0, 0, 0, 1, 0x65, 0xb8, 1, 2, 3,
]);

function options(): CastOptions {
  const video = replayInterface(accessUnits(stream), { fps: 60 });
  return {
    client: { video: { open: async () => {}, send: video.send, recv: video.recv, close: video.close },
      launch: async () => {} },
    health: new Health(false), want: { format: "h264" }, onFrame: () => {},
  };
}

test("panel cast claims video before launch and releases it after streaming", async () => {
  const o = options();
  const calls: string[] = [];
  const video = o.client.video;
  o.client = {
    video: { ...video, open: async () => { calls.push("open"); }, close: async () => { calls.push("close"); await video.close(); } },
    launch: async (index) => { calls.push(`launch:${index}`); },
  };
  const cast = await startCast(o);
  assert.equal(cast.info.pixfmt, 1);
  await cast.stop();
  assert.deepEqual(calls, ["open", "launch:0", "close"]);
});

test("panel cast releases video when launch fails", async () => {
  const o = options();
  let closed = false;
  const video = o.client.video;
  o.client = {
    video: { ...video, close: async () => { closed = true; await video.close(); } },
    launch: async () => { throw new Error("launch failed"); },
  };
  await assert.rejects(startCast(o), /launch failed/);
  assert.equal(closed, true);
  assert.equal(o.health.snapshot().state, "ended");
});

test("panel cast cancels a pending launch and releases video", async () => {
  const o = options();
  const controller = new AbortController();
  const calls: string[] = [];
  const video = o.client.video;
  o.signal = controller.signal;
  o.client = {
    video: { ...video, close: async () => { calls.push("close"); await video.close(); } },
    launch: async () => { calls.push("launch"); controller.abort(); await new Promise<void>(() => {}); },
  };
  await assert.rejects(startCast(o), /cancelled/);
  assert.deepEqual(calls, ["launch", "close"]);
  assert.equal(o.health.snapshot().state, "ended");
});

test("panel cast reports launch and cleanup failures", async () => {
  const o = options();
  o.client = {
    video: { ...o.client.video, close: async () => { throw new Error("close failed"); } },
    launch: async () => { throw new Error("launch failed"); },
  };
  await assert.rejects(startCast(o), /launch failed.*close failed/);
  assert.equal(o.health.snapshot().state, "ended");
});
