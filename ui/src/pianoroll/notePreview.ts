// Lets the user hear notes in the piano roll (T-170) with the live note commands (T-125). One voice: a new
// note ends the one before. The engine executes calls in the order they are sent, so a release is sent at once
// and always ends the note, also one whose start is not answered yet.
//
// Fast mouse movement must not build up a queue of old notes: while a start is not answered, glide() and
// slide() only remember the latest pitch, and the pitches in between are skipped.
//
// A failure is not reported: a track without an instrument, or an engine without an audio device, is silent.
import type { EngineClient } from "../engine/rpcClient";

/** Velocity of a pressed piano key and of notes drawn with the mouse. */
export const DEFAULT_VELOCITY = 100;
/** Length of the short sound of a drawn or moved note. */
export const SHORT_NOTE_SECONDS = 0.3;

interface Voice {
  pitch: number;
  velocity: number;
  /** Sounds until release() (a pressed key) instead of for SHORT_NOTE_SECONDS. */
  held: boolean;
}

export class NotePreview {
  /** The note started last; it may have ended by itself. */
  private voice: Voice | null = null;
  /** The latest note asked for while a start was not answered yet. */
  private next: Voice | null = null;
  private unanswered = 0;
  private holding = false;

  constructor(
    private readonly client: EngineClient,
    private readonly trackId: string,
  ) {}

  /** A piano key was pressed: it sounds until release() (the engine ends it after 30 s at the latest). */
  press(pitch: number): void {
    this.holding = true;
    this.start({ pitch, velocity: DEFAULT_VELOCITY, held: true });
  }

  /** The pressed pointer is on another key now. */
  glide(pitch: number): void {
    if (this.holding) this.startLatest({ pitch, velocity: DEFAULT_VELOCITY, held: true });
  }

  /** The key was let go. */
  release(): void {
    this.holding = false;
    if (this.next?.held === true) this.next = null;
    if (this.voice?.held === true) this.endVoice();
  }

  /** One short note at once (a drawn note). */
  strike(pitch: number, velocity: number): void {
    this.start({ pitch, velocity, held: false });
  }

  /** One short note for a new pitch while something moves. */
  slide(pitch: number, velocity: number): void {
    this.startLatest({ pitch, velocity, held: false });
  }

  /** Ends a held note and drops what has not started. A short note ends by itself. */
  stop(): void {
    this.release();
    this.next = null;
  }

  private startLatest(voice: Voice): void {
    if (this.unanswered === 0) this.start(voice);
    else this.next = this.voice?.pitch === voice.pitch ? null : voice;
  }

  private start(voice: Voice): void {
    this.next = null;
    if (this.voice !== null && (this.voice.held || this.voice.pitch !== voice.pitch)) this.endVoice();
    this.voice = voice;
    this.unanswered += 1;
    const { trackId } = this;
    const { pitch, velocity } = voice;
    const started: Promise<unknown> = voice.held
      ? this.client.call("track.noteOn", { trackId, pitch, velocity })
      : this.client.call("track.playNote", { trackId, pitch, velocity, seconds: SHORT_NOTE_SECONDS });
    started
      .catch(() => {
        if (this.voice === voice) this.voice = null;
      })
      .finally(() => {
        this.unanswered -= 1;
        if (this.unanswered === 0 && this.next !== null) this.start(this.next);
      });
  }

  private endVoice(): void {
    if (this.voice === null) return;
    const { trackId } = this;
    this.client.call("track.noteOff", { trackId, pitch: this.voice.pitch }).catch(() => undefined);
    this.voice = null;
  }
}
