export interface TimelineRow { t: number; source: string; raw: string; line: string }

// Bridge and kernel wall times drift with each uptime estimate. Compare the
// source timestamp and text instead, keeping duplicate rows within one tick.
export class TimelineWindow {
  private previous = new Map<string, Map<string, number>>();

  /** The lines not in the last read, by time; at most `limit` of each source. `rows` keep each
   *  source's own order: the goggles' clock can step back, so the newest row is not the latest time. */
  push(rows: TimelineRow[], limit = Infinity): string[] {
    const next = new Map<string, Map<string, number>>(), counts = new Map<string, number>();
    const fresh: TimelineRow[] = [];
    for (let i = rows.length - 1; i >= 0; i--) {
      const { source, raw } = rows[i];
      const count = counts.get(source) ?? 0;
      counts.set(source, count + 1);
      let seen = next.get(source);
      if (!seen) next.set(source, seen = new Map());
      const occurrence = (seen.get(raw) ?? 0) + 1;
      seen.set(raw, occurrence);
      if (count < limit && occurrence > (this.previous.get(source)?.get(raw) ?? 0)) fresh.push(rows[i]);
    }
    // a source without rows could not be read this time: its last window stays until it is back
    for (const [source, seen] of this.previous) if (!next.has(source)) next.set(source, seen);
    this.previous = next;
    return fresh.reverse().sort((a, b) => a.t - b.t).map((r) => r.line);
  }
}
