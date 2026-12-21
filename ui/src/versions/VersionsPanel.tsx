// Versions panel (T-082), a tab of the bottom panel: save the project's state as a named version (version.save),
// list the versions with their timestamps (version.list), switch to one (version.switch), pick the A/B pair
// (version.setAB; the transport bar's A/B button toggles it) and show what differs between two versions or a
// version and the current state (version.diff). Everything is an engine command, so an agent sees and does the
// same (MCP save_version, list_versions, switch_version, set_ab_version, diff_versions). Versions need a saved
// project (ADR-089): without one the panel says so instead of failing.
import type { CommandResult, Project, ProjectVersion } from "@vibe-daw/schema";
import { useEffect, useId, useRef, useState } from "react";
import type { EngineClient } from "../engine/rpcClient";
import type { VersionsState } from "./useVersions";
import {
  CURRENT_STATE,
  defaultABPair,
  formatVersionTime,
  versionIdLabel,
  versionInputProblem,
  versionLabel,
  versionLimits,
} from "./versionModel";

type VersionDiff = CommandResult<"version.diff">;

/** A shown diff, and whether the project changed since it was computed (only a diff against "current" can go stale). */
interface ShownDiff {
  result: VersionDiff;
  outdated: boolean;
}

function involvesCurrent(diff: VersionDiff): boolean {
  return diff.from === CURRENT_STATE || diff.to === CURRENT_STATE;
}

/** A chooser of a version (or the current state) by id. */
function VersionSelect({
  label,
  value,
  versions,
  includeCurrent,
  disabled,
  onChange,
}: {
  label: string;
  value: string;
  versions: readonly ProjectVersion[];
  includeCurrent: boolean;
  disabled: boolean;
  onChange: (id: string) => void;
}) {
  return (
    <label className="versions-select">
      <span aria-hidden="true">{label}</span>
      {/* Named by aria-label: the label element's text would include the option texts. */}
      <select
        aria-label={label}
        title={versionIdLabel(value, versions)}
        value={value}
        disabled={disabled}
        onChange={(event) => onChange(event.currentTarget.value)}
      >
        {includeCurrent ? <option value={CURRENT_STATE}>Current state</option> : null}
        {versions.map((version) => (
          <option key={version.id} value={version.id}>
            {versionLabel(version)}
          </option>
        ))}
      </select>
    </label>
  );
}

function DiffResult({
  diff,
  outdated,
  versions,
}: {
  diff: VersionDiff;
  outdated: boolean;
  versions: readonly ProjectVersion[];
}) {
  const hidden = diff.changeCount - diff.changes.length;
  return (
    <div className="versions-diff" data-testid="version-diff" data-outdated={outdated}>
      {outdated ? (
        <p className="versions-diff-outdated" data-testid="version-diff-outdated">
          The project changed since. Show the differences again to update them.
        </p>
      ) : null}
      <p className="versions-diff-heading">
        From {versionIdLabel(diff.from, versions)} to {versionIdLabel(diff.to, versions)}:{" "}
        {diff.changeCount === 1 ? "1 change" : `${String(diff.changeCount)} changes`}
      </p>
      <p className="versions-diff-summary" data-testid="version-diff-summary">
        {diff.summary}
      </p>
      {diff.changes.length > 0 ? (
        <ol className="versions-diff-changes" aria-label="Changes">
          {diff.changes.map((change, index) => (
            <li key={index} data-kind={change.kind}>
              {change.description}
            </li>
          ))}
        </ol>
      ) : null}
      {diff.truncated && hidden > 0 ? (
        <p className="dialog-hint">
          … and {hidden === 1 ? "1 more change" : `${String(hidden)} more changes`} (counted in the summary).
        </p>
      ) : null}
    </div>
  );
}

export function VersionsPanel({
  client,
  project,
  canEdit,
  state,
}: {
  client: EngineClient;
  project: Project | null;
  canEdit: boolean;
  /** Version list and in-flight flag, shared with the transport bar's A/B button (useVersions in App). */
  state: VersionsState;
}) {
  const path = project?.path;
  const { list, failed, busy, run } = state;
  const versions = list?.versions ?? [];
  const ab = project?.ab;

  const [name, setName] = useState("");
  const [note, setNote] = useState("");
  // The last thing done, for the status line (e.g. which automatic version kept unsaved changes).
  const [info, setInfo] = useState<string | null>(null);
  // Chooser values the user picked; null = the defaults (the A/B pair, the newest versions).
  const [abChoice, setAbChoice] = useState<{ a: string; b: string } | null>(null);
  const [diffChoice, setDiffChoice] = useState<{ from: string; to: string } | null>(null);
  const [diff, setDiff] = useState<ShownDiff | null>(null);
  // Counts project.changed notifications, so a diff against "current" that was computed while the project
  // changed is shown as outdated too.
  const changeCount = useRef(0);
  useEffect(
    () =>
      client.onNotification("project.changed", () => {
        changeCount.current += 1;
        setDiff((shown) =>
          shown !== null && !shown.outdated && involvesCurrent(shown.result)
            ? { ...shown, outdated: true }
            : shown,
        );
      }),
    [client],
  );
  const nameId = useId();
  const noteId = useId();

  // A different project (new, open, save-as elsewhere) has different versions: forget the choices made for the
  // old one. Adjusting state while rendering, as React recommends.
  const [shownPath, setShownPath] = useState(path);
  if (shownPath !== path) {
    setShownPath(path);
    setAbChoice(null);
    setDiffChoice(null);
    setDiff(null);
    setInfo(null);
  }

  const known = (id: string, current: boolean): boolean =>
    (current && id === CURRENT_STATE) || versions.some((version) => version.id === id);
  const abDefault = defaultABPair(versions, ab);
  const pair =
    abChoice !== null && known(abChoice.a, false) && known(abChoice.b, false) ? abChoice : abDefault;
  const diffDefault = { from: list?.current ?? versions[versions.length - 1]?.id ?? "", to: CURRENT_STATE };
  const compared =
    diffChoice !== null && known(diffChoice.from, true) && known(diffChoice.to, true)
      ? diffChoice
      : diffDefault;

  if (project === null) return <p className="panel-hint">No project open.</p>;
  if (path === undefined)
    return (
      <p className="panel-hint" data-testid="versions-unsaved">
        Versions are stored in the project folder. Save the project first (File &gt; Save As…), then save
        versions here.
      </p>
    );

  const problem = versionInputProblem(name, note);
  const save = (): void => {
    if (problem !== null || busy) return;
    const params = note.trim().length > 0 ? { name: name.trim(), note } : { name: name.trim() };
    void run("save the version", () => client.call("version.save", params)).then((result) => {
      if (result === null) return;
      setName("");
      setNote("");
      setInfo(`Saved ${versionLabel(result.version)}.`);
    });
  };
  const keptAs = (autoVersion: ProjectVersion | undefined): string =>
    autoVersion === undefined ? "" : ` Unsaved changes were kept as ${versionLabel(autoVersion)}.`;
  const switchTo = (version: ProjectVersion): void => {
    void run(`switch to ${version.id}`, () => client.call("version.switch", { id: version.id })).then(
      (result) => {
        if (result !== null) setInfo(`Switched to ${versionLabel(version)}.${keptAs(result.autoVersion)}`);
      },
    );
  };
  const setAB = (): void => {
    void run("set the A/B pair", () => client.call("version.setAB", pair)).then((result) => {
      if (result !== null)
        setInfo(
          `A: ${versionIdLabel(result.ab.a, versions)}, B: ${versionIdLabel(result.ab.b, versions)}. ` +
            `Use the A/B button in the transport bar to switch.${keptAs(result.autoVersion)}`,
        );
    });
  };
  const showDiff = (): void => {
    const before = changeCount.current;
    void run("compare the versions", () => client.call("version.diff", compared)).then((result) => {
      if (result !== null)
        setDiff({ result, outdated: changeCount.current !== before && involvesCurrent(result) });
    });
  };

  return (
    <div className="versions-panel" data-testid="versions-panel">
      <div className="versions-column">
        <form
          className="versions-save"
          aria-label="Save version"
          onSubmit={(event) => {
            event.preventDefault();
            save();
          }}
        >
          <h3 className="versions-heading">Save version</h3>
          <label className="versions-field" htmlFor={nameId}>
            Name
          </label>
          <input
            id={nameId}
            type="text"
            value={name}
            maxLength={versionLimits.nameMax}
            placeholder="e.g. Chorus with strings"
            disabled={!canEdit}
            onChange={(event) => setName(event.currentTarget.value)}
          />
          <label className="versions-field" htmlFor={noteId}>
            Note (optional)
          </label>
          <textarea
            id={noteId}
            value={note}
            rows={2}
            maxLength={versionLimits.noteMax}
            disabled={!canEdit}
            onChange={(event) => setNote(event.currentTarget.value)}
          />
          <button
            type="submit"
            className="dialog-primary"
            disabled={!canEdit || busy || problem !== null}
            title={problem ?? "Save the current state as a new version"}
          >
            Save version
          </button>
        </form>
      </div>

      <section className="versions-column versions-list" aria-label="Saved versions">
        <h3 className="versions-heading">Versions</h3>
        {list === null ? (
          <p className="dialog-hint">{failed ? "Could not read the versions." : "Loading…"}</p>
        ) : versions.length === 0 ? (
          <p className="dialog-hint">No versions yet. Save one to come back to this state later.</p>
        ) : (
          <table className="versions-table">
            <thead>
              <tr>
                <th scope="col">Version</th>
                <th scope="col">Saved</th>
                <th scope="col">
                  <span className="visually-hidden">Actions</span>
                </th>
              </tr>
            </thead>
            <tbody>
              {[...versions].reverse().map((version) => {
                const isCurrent = list.current === version.id;
                const slot = ab?.a === version.id ? "A" : ab?.b === version.id ? "B" : null;
                return (
                  <tr
                    key={version.id}
                    data-version-id={version.id}
                    data-current={isCurrent}
                    aria-current={isCurrent ? "true" : undefined}
                  >
                    <td>
                      <span className="versions-id">{version.id}</span>{" "}
                      <span className="versions-name">{version.name}</span>
                      {version.auto ? <span className="versions-badge">auto</span> : null}
                      {isCurrent ? (
                        <span className="versions-badge versions-badge-current">current</span>
                      ) : null}
                      {slot !== null ? (
                        <span className="versions-badge versions-badge-slot">{slot}</span>
                      ) : null}
                      {version.note !== undefined ? (
                        <div className="versions-note">{version.note}</div>
                      ) : null}
                    </td>
                    <td className="versions-time" title={version.timestamp}>
                      {formatVersionTime(version.timestamp)}
                    </td>
                    <td>
                      <button
                        type="button"
                        className="versions-switch"
                        aria-label={`Switch to ${versionLabel(version)}`}
                        disabled={!canEdit || busy}
                        onClick={() => switchTo(version)}
                      >
                        Switch
                      </button>
                    </td>
                  </tr>
                );
              })}
            </tbody>
          </table>
        )}
        <p className="versions-info" role="status">
          {info ?? ""}
        </p>
      </section>

      <div className="versions-column">
        <section className="versions-ab" aria-label="A/B comparison">
          <h3 className="versions-heading">A/B comparison</h3>
          <div className="versions-row">
            <VersionSelect
              label="A"
              value={pair.a}
              versions={versions}
              includeCurrent={false}
              disabled={!canEdit || versions.length < 2}
              onChange={(a) => setAbChoice({ ...pair, a })}
            />
            <VersionSelect
              label="B"
              value={pair.b}
              versions={versions}
              includeCurrent={false}
              disabled={!canEdit || versions.length < 2}
              onChange={(b) => setAbChoice({ ...pair, b })}
            />
            <button
              type="button"
              disabled={!canEdit || busy || versions.length < 2 || pair.a === pair.b || pair.a === ""}
              title={pair.a === pair.b ? "Pick two different versions" : "Compare these versions by ear"}
              onClick={setAB}
            >
              Set A/B
            </button>
          </div>
        </section>
        <section className="versions-compare" aria-label="Compare versions">
          <h3 className="versions-heading">Differences</h3>
          <div className="versions-row">
            <VersionSelect
              label="From"
              value={compared.from}
              versions={versions}
              includeCurrent
              disabled={versions.length === 0}
              onChange={(from) => setDiffChoice({ ...compared, from })}
            />
            <VersionSelect
              label="To"
              value={compared.to}
              versions={versions}
              includeCurrent
              disabled={versions.length === 0}
              onChange={(to) => setDiffChoice({ ...compared, to })}
            />
            <button
              type="button"
              disabled={
                busy || versions.length === 0 || compared.from === compared.to || compared.from === ""
              }
              onClick={showDiff}
            >
              Show differences
            </button>
          </div>
          {diff !== null ? (
            <DiffResult diff={diff.result} outdated={diff.outdated} versions={versions} />
          ) : null}
        </section>
      </div>
    </div>
  );
}
