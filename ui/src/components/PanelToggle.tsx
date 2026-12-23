// Small button that collapses or expands a panel (Ableton's triangle toggles).
const arrows = {
  left: "M10 3 5 8l5 5z",
  right: "m6 3 5 5-5 5z",
  up: "M3 10l5-5 5 5z",
  down: "m3 6 5 5 5-5z",
};

export function PanelToggle({
  label,
  controls,
  expanded,
  arrow,
  onClick,
}: {
  label: string;
  controls: string;
  expanded: boolean;
  arrow: keyof typeof arrows;
  onClick: () => void;
}) {
  return (
    <button
      type="button"
      className="panel-toggle"
      aria-label={label}
      title={label}
      aria-controls={controls}
      aria-expanded={expanded}
      onClick={onClick}
    >
      <svg viewBox="0 0 16 16" aria-hidden="true">
        <path d={arrows[arrow]} />
      </svg>
    </button>
  );
}
