import { panelLimits, type PanelClient } from "#tg/panel";
import { accessUnit, type AccessUnit } from "./h264.ts";
import type { Health } from "./health.ts";
import { hello, newNonce, PIXFMT, ping, quit, Reader, type Info, type Want } from "./wire.ts";

export interface CastOptions {
  client: Pick<PanelClient, "stream" | "launch">;
  want: Want;
  health: Health;
  onFrame: (data: Uint8Array, info: Info, ptsUs: number, au: AccessUnit | null) => void;
  onLog?: (line: string) => void;
  /** gives up the start: no stream is opened after it */
  signal?: AbortSignal;
}

export interface Cast {
  info: Info;
  /** resolves with why the session ended */
  ended: Promise<string>;
  /** the session ended on a transport or parsing error or a bridge gone silent, not because either side ended it */
  failed: () => boolean;
  stop: (why?: string) => Promise<void>;
}

/** The bridge answers HELO with INFO within this long; NV12 longer: its INFO waits for the first frame, from
 *  either of two channels it tries in turn. */
const INFO_MS = 5000;
const NV12_INFO_MS = 2 * panelLimits.liveviewFirstFrameMs + 6000;
/** A liveview source that gives no frame within this long is taken as unavailable. */
const FIRST_FRAME_MS = 4000;
/** Stopping waits this long for QUIT to go out, and again for the stream to close. */
const STOP_WAIT_MS = 1000;
const PING_MS = 1000;
/** A started cast that hears nothing this long has lost its bridge (STAT comes every second): one
 *  that was killed may send no DONE. */
const SILENT_MS = 4000;
const CANCELLED = "the start was cancelled";

/** Resolves with CANCELLED once `signal` aborts; never without one. */
function cancelledBy(signal?: AbortSignal): Promise<string> {
  return new Promise<string>((ok) => {
    if (signal?.aborted) ok(CANCELLED);
    else signal?.addEventListener("abort", () => ok(CANCELLED), { once: true });
  });
}

interface Deadline { expired: Promise<string>; cancel: () => void }

/** Resolves with `why` after `ms`, unless cancelled. */
function deadline(ms: number, why: string): Deadline {
  let t: ReturnType<typeof setTimeout>;
  const expired = new Promise<string>((ok) => { t = setTimeout(() => ok(why), ms); });
  return { expired, cancel: () => clearTimeout(t) };
}

/** A promise and the function that resolves it. */
function signal<T>() {
  let resolve!: (v: T) => void;
  const promise = new Promise<T>((ok) => { resolve = ok; });
  return { promise, resolve };
}

export async function startCast(o: CastOptions): Promise<Cast> {
  const where = "link stream";
  const cancelled = cancelledBy(o.signal);
  const startFailed = (e: unknown) => { o.health.end(e instanceof Error ? e.message : String(e)); return e; };
  // the bridge first (it listens for the stream once it answers), then its stream; a cancel does
  // not wait for a launch already sent (that bridge, never opened, exits after its first-client
  // time) or for a stream being opened (it is closed when it arrives)
  const video = o.client.stream;
  let opened = false;
  try {
    if (o.signal?.aborted) throw new Error(CANCELLED);
    const launched = await Promise.race([o.client.launch(0), cancelled]);
    if (typeof launched === "string" || o.signal?.aborted) throw new Error(CANCELLED);
    const opening = video.open({ pid: launched.pid });   // only the instance just launched answers
    if (await Promise.race([opening.then(() => ""), cancelled]) === CANCELLED) {
      void opening.then(() => video.close().catch(() => {}), () => {});
      throw new Error(CANCELLED);
    }
    opened = true;
    if (o.signal?.aborted) throw new Error(CANCELLED);
  } catch (error) {
    if (opened) {
      try { await video.close(); }
      catch (closeError) {
        throw startFailed(new AggregateError([error, closeError], `cast start failed: ${String(error)}; stream close failed: ${String(closeError)}`));
      }
    }
    throw startFailed(error);
  }
  const h = o.health;
  const nonce = newNonce();
  const reader = new Reader(nonce);
  let info: Info | null = null;
  let running = true, failed = false;
  const ended = signal<string>();
  const gotInfo = signal<Info>();
  const gotFrame = signal<void>();

  // sends go out in order
  let tail: Promise<void> = Promise.resolve();
  let heard = performance.now();
  const transport = "link";
  // a transport failure or a silent bridge after the start ends the cast as failed and releases the transport
  const lost = (why: string) => { if (running) { failed = true; void stop(why); } };
  const send = (b: Uint8Array) => (tail = tail.then(() => video.send(b)).catch((e) => lost(`${transport}: ${(e as Error).message}`)));
  const pinger = setInterval(() => {
    if (info && performance.now() - heard > SILENT_MS) lost(`the Screen Cast bridge sent nothing for ${SILENT_MS / 1000} s`);
    else send(ping(performance.now() * 1000));
  }, PING_MS);

  // every caller waits for the one shutdown: a retry must not start while it can still end the shared health
  let stopping: Promise<void> | undefined;
  const stop = (why = "stopped") => stopping ??= (async () => {
    running = false;
    clearInterval(pinger);
    // only once answered: a bridge that has not answered has nothing to quit
    if (info) send(quit());
    // the bridge may be gone or not reading: QUIT and the close are best-effort, bounded
    await Promise.race([tail, deadline(STOP_WAIT_MS, "").expired]);
    await Promise.race([video.close().catch(() => {}), deadline(STOP_WAIT_MS, "").expired]);
    h.end(why);
    ended.resolve(why);
  })();

  (async () => {
    try {
      while (running) {
        const chunk = await video.recv();
        if (!running) break;              // stop() ran while the read was pending: nothing more reaches the caller
        heard = performance.now();
        h.rx(chunk.length);
        for (const m of reader.push(chunk)) {
          if (!running) break;
          if (m.type === "info") { info = m.info; h.start(m.info); gotInfo.resolve(m.info); }
          else if (m.type === "frame" && info) {
            const au = info.pixfmt === PIXFMT.H264 ? accessUnit(m.data) : null;
            h.frame(m.data.length, au ? au.key : true, m.ptsUs);
            o.onFrame(m.data, info, m.ptsUs, au);
            gotFrame.resolve();
          }
          else if (m.type === "stat") h.stat(m.stat);
          else if (m.type === "pong") h.clock.sample(m.pcUs, m.deviceUs, performance.now() * 1000);
          else if (m.type === "done") { await stop(`the goggles ended the cast: ${m.reason}`); return; }
        }
      }
    } catch (e) {
      lost(`${transport}: ${(e as Error).message}`);
    }
  })();

  /** The session up to `step`, or why it failed (the session is stopped then). */
  const until = async <T>(step: Promise<T>, d: Deadline): Promise<T> => {
    const r = await Promise.race([step, ended.promise, d.expired, cancelled]);
    d.cancel();
    if (typeof r !== "string") return r;
    await stop(r);
    throw new Error(r);
  };

  send(ping(performance.now() * 1000));
  send(hello(nonce, o.want));
  const first = await until(gotInfo.promise, deadline(o.want.format === "nv12" ? NV12_INFO_MS : INFO_MS, `the Screen Cast bridge did not answer on the ${where}`));
  // INFO then DONE is a refusal for any format: a frame, or the end, decides
  await until(gotFrame.promise, deadline(FIRST_FRAME_MS, `no frame within ${FIRST_FRAME_MS / 1000} s`));
  if (reader.skipped) o.onLog?.(`skipped ${reader.skipped} bytes of an earlier session`);
  return { info: first, failed: () => failed, ended: ended.promise, stop };
}
