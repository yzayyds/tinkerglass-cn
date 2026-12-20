type Pending = {
  bytes: Uint8Array;
  video: boolean;
  resolve(): void;
  reject(error: unknown): void;
};

/** Serialize USB records, reserving bounded space for control messages. */
export class StreamWriter {
  private queue: Pending[] = [];
  private active = false;
  private videoCount = 0;
  private recovery = false;
  private failure: unknown;
  private failed = false;
  private closed = false;

  private readonly send: (bytes: Uint8Array) => Promise<void>;

  constructor(send: (bytes: Uint8Array) => Promise<void>) { this.send = send; }

  get queuedVideo(): number { return this.videoCount; }
  get needsKeyframe(): boolean { return this.recovery; }

  video(bytes: Uint8Array, keyframe: boolean): Promise<void> | null {
    if (this.recovery && !keyframe) return null;
    if (this.videoCount >= 4) { this.recovery = true; return null; }
    if (keyframe) this.recovery = false;
    return this.enqueue(bytes, true);
  }

  control(bytes: Uint8Array): Promise<void> {
    if (this.queue.filter((item) => !item.video).length >= 16)
      return Promise.reject(new Error("video USB control queue full"));
    return this.enqueue(bytes, false);
  }

  private enqueue(bytes: Uint8Array, video: boolean): Promise<void> {
    if (this.closed) return Promise.reject(new Error("video USB writer closed"));
    if (this.failed) return Promise.reject(this.failure);
    if (video) this.videoCount++;
    const result = new Promise<void>((resolve, reject) => {
      const item = { bytes, video, resolve, reject };
      if (video) this.queue.push(item);
      else {
        const index = this.queue.findIndex((entry) => entry.video);
        if (index < 0) this.queue.push(item);
        else this.queue.splice(index, 0, item);
      }
    });
    void this.pump();
    return result;
  }

  private async pump(): Promise<void> {
    if (this.active) return;
    this.active = true;
    while (this.queue.length) {
      const item = this.queue.shift()!;
      try {
        await this.send(item.bytes);
        item.resolve();
      } catch (error) {
        this.failed = true;
        this.failure = error;
        item.reject(error);
        for (const pending of this.queue.splice(0)) {
          if (pending.video) this.videoCount--;
          pending.reject(error);
        }
      } finally {
        if (item.video) this.videoCount--;
      }
    }
    this.active = false;
  }

  discardVideo(): void {
    const retained: Pending[] = [];
    for (const item of this.queue) {
      if (item.video) { this.videoCount--; item.resolve(); }
      else retained.push(item);
    }
    this.queue = retained;
  }

  close(): void {
    this.closed = true;
    this.discardVideo();
  }
}
