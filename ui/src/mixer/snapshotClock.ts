// Orders project snapshots for the mixer controls (T-055). The engine answers a command before it
// broadcasts the project.changed that carries the change, and both travel in order on the same socket, so
// "the first snapshot received after the answer" always contains the sent change (or a newer one). The
// clock counts the project.changed notifications as they are received and remembers which count each
// Track object arrived with. A control can then tell whether the snapshot it renders is newer than the
// answer to its command, even when React renders the snapshots later than they were received (several
// quick commands can be answered before the first snapshot is rendered).
import type { Project } from "@vibe-daw/schema";

/**
 * What usePendingValue needs to order snapshots: a clock reading and whether a snapshot object arrived
 * after a reading. SnapshotClock orders project snapshots; T-054's ParameterClock orders device parameter
 * lists.
 */
export interface SnapshotOrder {
  now(): number;
  isNewer(snapshot: object, time: number): boolean | null;
}

export class SnapshotClock implements SnapshotOrder {
  private count = 0;
  private readonly receivedAt = new WeakMap<object, number>();

  /** Records a received project.changed notification (its project snapshot, if any). */
  received(project: Project | undefined): void {
    this.count += 1;
    if (project === undefined) return;
    for (const track of project.tracks) {
      this.receivedAt.set(track, this.count);
      // Clip objects too: the audio clip gain and fade handles order their pending values by them (T-101).
      for (const clip of track.clips) this.receivedAt.set(clip, this.count);
    }
    this.receivedAt.set(project.master, this.count); // the master strip's snapshot (T-056)
  }

  /** The number of project.changed notifications received so far. */
  now(): number {
    return this.count;
  }

  /**
   * True if `snapshot` (a Track, Clip or the Master object) arrived after the clock read `time`, false if it arrived at or
   * before it, null if it did not come with a project.changed notification (e.g. a project.get result).
   */
  isNewer(snapshot: object, time: number): boolean | null {
    const at = this.receivedAt.get(snapshot);
    return at === undefined ? null : at > time;
  }
}
