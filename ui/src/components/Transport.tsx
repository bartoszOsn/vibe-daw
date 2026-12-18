import type { Project } from "@vibe-daw/schema";

// Placeholder: playback commands do not exist yet, so the buttons are disabled.
export function Transport({ project }: { project: Project | null }) {
  const tempo = project === null ? "—" : project.tempoBpm.toFixed(2);
  const signature =
    project === null ? "—" : `${project.timeSignature.numerator}/${project.timeSignature.denominator}`;
  return (
    <div className="transport" role="group" aria-label="Transport">
      <div className="lcd" aria-label="Tempo">
        <span className="lcd-value">{tempo}</span>
        <span className="lcd-unit">BPM</span>
      </div>
      <div className="lcd" aria-label="Time signature">
        <span className="lcd-value">{signature}</span>
      </div>
      <button type="button" className="transport-button" aria-label="Play" disabled>
        <svg viewBox="0 0 16 16" aria-hidden="true">
          <path d="M4 2.5v11l9-5.5z" />
        </svg>
      </button>
      <button type="button" className="transport-button" aria-label="Stop" disabled>
        <svg viewBox="0 0 16 16" aria-hidden="true">
          <rect x="3.5" y="3.5" width="9" height="9" />
        </svg>
      </button>
    </div>
  );
}
