// The headphones switch in the piano roll's toolbar.
import "./PreviewSwitch.css";

export function PreviewSwitch({ on, onChange }: { on: boolean; onChange: (on: boolean) => void }) {
  return (
    <button
      type="button"
      className="pianoroll-preview-switch"
      aria-label="Hear notes"
      aria-pressed={on}
      title="Hear notes: piano keys, and notes you draw or move up and down"
      data-testid="pianoroll-preview"
      onClick={() => onChange(!on)}
    >
      <svg viewBox="0 0 16 16" aria-hidden="true">
        <path className="pianoroll-preview-band" d="M2.8 10V8.2a5.2 5.2 0 0 1 10.4 0V10" />
        <rect x="1.8" y="8.8" width="3.2" height="5" rx="1" />
        <rect x="11" y="8.8" width="3.2" height="5" rx="1" />
      </svg>
    </button>
  );
}
