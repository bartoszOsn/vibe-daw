import type { Project } from "@vibe-daw/schema";
import { type CSSProperties, type ReactNode, useCallback, useEffect, useRef, useState } from "react";
import appIcon from "../../app/icon/icon.svg";
import { ArrangementView } from "./arrangement/ArrangementView";
import { useAudioImport } from "./arrangement/useAudioImport";
import { useNativeFileDrop } from "./arrangement/useNativeFileDrop";
import { type TrackEditing, useTrackEditing } from "./arrangement/useTrackEditing";
import { useDeviceAdding, useDeviceDrop } from "./browser/useDeviceAdding";
import { usePluginCatalog } from "./browser/usePluginCatalog";
import { BROWSER_PANEL_ID, BrowserPanel } from "./components/BrowserPanel";
import { ConnectionIndicator } from "./components/ConnectionIndicator";
import { ConnectAiButton } from "./connect/ConnectAiDialog";
import { ContextMenu, type ContextMenuItem } from "./components/ContextMenu";
import { DETAIL_PANEL_ID, DetailPanel } from "./components/DetailPanel";
import { TextFieldMenu } from "./components/TextFieldMenu";
import { Transport } from "./components/Transport";
import { ProjectReplacementContext } from "./engine/projectReplacement";
import { useEngineProject } from "./engine/useEngineProject";
import { useExportDialog } from "./export/ExportDialog";
import { nativeAudioFilePicker, nativeProjectFilePicker } from "./files/filePicker";
import { usePathInputPicker } from "./files/PathInputDialog";
import { useRecoveryPrompt } from "./files/RecoveryDialog";
import { isReadOnlyEngineUrl } from "./files/recoveryText";
import { useUnsavedChangesDialog } from "./files/UnsavedChangesDialog";
import { Splitter } from "./layout/Splitter";
import { clamp, layoutCssVariables, layoutLimits, useLayoutState } from "./layout/layoutState";
import { useElementSize } from "./layout/useElementSize";
import { MenuBar } from "./menu/MenuBar";
import { isEditableTarget } from "./keyboard/isEditableTarget";
import { DeviceChain } from "./mixer/DeviceChain";
import { useMeterStore } from "./mixer/meterStore";
import { useDeviceFolding } from "./mixer/useDeviceFolding";
import { useEditorAvailability } from "./devices/useEditorAvailability";
import { MixerView } from "./mixer/MixerView";
import {
  type ComparisonChoices,
  ComparisonContext,
  useComparisonChoices,
} from "./panels/eq/comparisonChoice";
import { type Mixer, MixerContext, useMixer } from "./mixer/useMixer";
import { useProjectCommands } from "./menu/useProjectCommands";
import { PianoRoll } from "./pianoroll/PianoRoll";
import { usePreferencesDialog } from "./preferences/PreferencesDialog";
import { useTransportStore } from "./transport/transportStore";
import { useVersions } from "./versions/useVersions";
import { VersionsPanel } from "./versions/VersionsPanel";

const { browserWidth: browserLimits, detailHeight: detailLimits } = layoutLimits;
/** Track list while no project is loaded; one constant so memoised consumers keep their props. */
const NO_TRACKS: Project["tracks"] = [];

/** Items of the track header column's context menu (on a track or on the empty part below them). */
function trackMenuItems(
  editing: TrackEditing,
  canEdit: boolean,
  tracks: Project["tracks"],
  importAudio: (trackId: string) => void,
): ContextMenuItem[] {
  const { menu, actions } = editing;
  const items: ContextMenuItem[] = [
    {
      label: "Insert MIDI track",
      shortcut: "Ctrl+Shift+T",
      disabled: !canEdit,
      onSelect: () => actions.add("midi"),
    },
    {
      label: "Insert audio track",
      shortcut: "Ctrl+T",
      disabled: !canEdit,
      onSelect: () => actions.add("audio"),
    },
  ];
  const trackId = menu?.trackId ?? null;
  if (trackId !== null) {
    if (tracks.find((track) => track.id === trackId)?.kind === "audio") {
      items.push({ label: "Import audio…", disabled: !canEdit, onSelect: () => importAudio(trackId) });
    }
    items.push(
      { label: "Rename", shortcut: "F2", disabled: !canEdit, onSelect: () => actions.startRename(trackId) },
      { label: "Delete", shortcut: "Del", disabled: !canEdit, onSelect: () => actions.remove(trackId, true) },
    );
  }
  return items;
}

/** What the controls of the mixer and of the devices read from the app. */
function ControlContexts({
  mixer,
  comparison,
  projectReplacements,
  children,
}: {
  mixer: Mixer;
  comparison: ComparisonChoices;
  projectReplacements: () => number;
  children: ReactNode;
}) {
  return (
    <ProjectReplacementContext.Provider value={projectReplacements}>
      <MixerContext.Provider value={mixer}>
        <ComparisonContext.Provider value={comparison}>{children}</ComparisonContext.Provider>
      </MixerContext.Provider>
    </ProjectReplacementContext.Provider>
  );
}

export function App({ engineUrl }: { engineUrl: string }) {
  const { client, status, project, error, projectReplacements, projectNumber } = useEngineProject(engineUrl);
  const [commandError, setCommandError] = useState<string | null>(null);
  const connected = status === "open";
  const canEdit = connected && project !== null;
  const transport = useTransportStore(client, status);
  const showCommandError = useCallback((text: string) => setCommandError(text), []);

  // MIDI clip shown in the detail panel's piano roll (T-030): view state, opened by double-clicking a clip.
  const [openClipId, setOpenClipId] = useState<string | null>(null);
  // Track or master ("master") whose device chain the detail panel shows (T-056); view state like the
  // open clip. Opening one closes the other. Clicking a track header shows its devices (T-053, Ableton's
  // device view), without taking the focus or switching the bottom panel's tab.
  const [devicesChannelId, setDevicesChannelId] = useState<string | null>(null);
  const showPressedTrackDevices = useCallback((trackId: string): void => {
    setDevicesChannelId(trackId);
    setOpenClipId(null);
  }, []);
  // Folded devices in the device chain view (T-053): view state for the session.
  const deviceFolding = useDeviceFolding(client);
  // Which track each EQ graph is compared with (T-166): also view state for the session.
  const comparison = useComparisonChoices(project, projectNumber);
  const editorAvailability = useEditorAvailability(client);

  // Track commands from the header column, buttons, menu and shortcuts. The project is not changed here:
  // every change arrives through project.changed like any other change.
  const trackEditing = useTrackEditing({
    client,
    tracks: project?.tracks ?? NO_TRACKS,
    canEdit,
    onError: setCommandError,
    onPressed: showPressedTrackDevices,
  });
  const { actions: trackActions, menu: trackMenu } = trackEditing;

  const message = commandError ?? error;

  // Track header mixer controls and level meters (T-055).
  const meters = useMeterStore(client);
  const mixer = useMixer({ client, meters, canEdit, onError: showCommandError });

  // Versions (T-082): one list and in-flight flag for the Versions panel and the transport bar's A/B button.
  const versions = useVersions(client, project?.path, showCommandError);

  // "Import audio…" (T-033) and File > Open / Save As (T-034): the desktop app's native dialogs when the
  // bridge (window.vibeNative, T-035) is there, otherwise a path field. The hook always runs so the hook
  // order never changes.
  const pathInput = usePathInputPicker();
  const [nativeAudioPicker] = useState(nativeAudioFilePicker);
  const [nativeProjectPicker] = useState(nativeProjectFilePicker);
  const importAudio = useAudioImport({
    client,
    project,
    canEdit,
    picker: nativeAudioPicker ?? pathInput.picker,
    onError: setCommandError,
  });

  // Audio files dropped on an audio track in the desktop app (T-035; the bridge reports their paths).
  useNativeFileDrop({ client, project, canEdit, onError: setCommandError });

  // File and Edit menus, Ctrl+Z / Ctrl+Shift+Z / Ctrl+S ... and the window title (T-034).
  const unsavedChanges = useUnsavedChangesDialog();
  const projectCommands = useProjectCommands({
    client,
    project: connected ? project : null,
    canEdit,
    picker: nativeProjectPicker ?? pathInput.picker,
    confirmUnsaved: unsavedChanges.confirmUnsaved,
    onError: setCommandError,
  });

  // File > Export Audio… and Ctrl/Cmd+Shift+R (T-085).
  const exportDialog = useExportDialog({ client, project: connected ? project : null, canEdit });

  const [readOnlyConnection] = useState(() => isReadOnlyEngineUrl(engineUrl));

  // Options > Preferences… and Ctrl/Cmd+, (T-076): audio device and MIDI inputs; needs no project. A read-only
  // connection only shows them (the engine refuses audio.setDevice / midi.setInputEnabled there).
  const preferencesDialog = usePreferencesDialog({
    client,
    connected,
    canEdit: connected && !readOnlyConnection,
  });

  // Unsaved work of an engine that stopped before it was saved (T-086): offered once after connecting.
  // Restore asks Save / Don't save / Cancel first, like New and Open; not offered on a read-only connection.
  const recoveryDialog = useRecoveryPrompt({
    client,
    status,
    readOnly: readOnlyConnection,
    confirmReplace: projectCommands.confirmReplace,
    onError: showCommandError,
  });

  // Incremented when a clip is opened with the keyboard, so the piano roll takes the focus (T-031).
  const [pianoRollFocusRequest, setPianoRollFocusRequest] = useState(0);
  // The last request the note editor acted on: each request focuses it once, not every later mount.
  const handledPianoRollFocusRequest = useRef(0);
  const takePianoRollFocusRequest = useCallback((): boolean => {
    if (pianoRollFocusRequest === handledPianoRollFocusRequest.current) return false;
    handledPianoRollFocusRequest.current = pianoRollFocusRequest;
    return true;
  }, [pianoRollFocusRequest]);
  // Incremented when the device chain is opened from the mixer, so it takes the focus once.
  const [deviceFocusRequest, setDeviceFocusRequest] = useState(0);
  const handledDeviceFocusRequest = useRef(0);
  const takeDeviceFocusRequest = useCallback((): boolean => {
    if (deviceFocusRequest === handledDeviceFocusRequest.current) return false;
    handledDeviceFocusRequest.current = deviceFocusRequest;
    return true;
  }, [deviceFocusRequest]);
  // A new or opened project replaces every clip, and its clip ids may repeat the old ones: close the clip.
  useEffect(
    () =>
      client.onNotification("project.changed", ({ cause }) => {
        if (cause === "project.new" || cause === "project.open" || cause === "recovery.restore") {
          setOpenClipId(null);
          setDevicesChannelId(null);
        }
      }),
    [client],
  );

  // Panel sizes are limited to what fits next to a minimum-size arrangement. The stored sizes are kept, so
  // a panel gets its size back when the window grows again.
  const [layout, updateLayout] = useLayoutState();
  const workspaceRef = useRef<HTMLDivElement>(null);
  const centerRef = useRef<HTMLDivElement>(null);
  const workspace = useElementSize(workspaceRef);
  const center = useElementSize(centerRef);
  const browserMax =
    workspace.width > 0
      ? Math.min(
          browserLimits.max,
          workspace.width - layoutLimits.arrangementMinWidth - layoutLimits.splitter,
        )
      : browserLimits.max;
  const detailMax =
    center.height > 0
      ? Math.min(detailLimits.max, center.height - layoutLimits.arrangementMinHeight - layoutLimits.splitter)
      : detailLimits.max;
  const browserWidth = Math.round(clamp(layout.browserWidth, browserLimits.min, browserMax));
  const detailHeight = Math.round(clamp(layout.detailHeight, detailLimits.min, detailMax));

  /** Opens a MIDI clip in the piano roll: the detail tab of the (expanded) bottom panel. */
  const openClip = (clipId: string): void => {
    setOpenClipId(clipId);
    setDevicesChannelId(null);
    updateLayout({ detailCollapsed: false, bottomView: "detail" });
  };
  const showDevices = useCallback(
    (channelId: string): void => {
      setDevicesChannelId(channelId);
      setOpenClipId(null);
      setDeviceFocusRequest((value) => value + 1);
      updateLayout({ detailCollapsed: false, bottomView: "detail" });
    },
    [updateLayout],
  );
  const addReturn = useCallback(() => trackActions.add("return"), [trackActions]);

  // Device browser (T-052): the plugin catalogue, and adding its items to tracks by double-click, Enter or
  // drag and drop. After a device is added the channel's device chain is shown (without taking the focus).
  const catalog = usePluginCatalog({ client, status, onError: showCommandError });
  const revealDevices = useCallback(
    (channelId: string): void => {
      setDevicesChannelId(channelId);
      setOpenClipId(null);
      updateLayout({ detailCollapsed: false, bottomView: "detail" });
    },
    [updateLayout],
  );
  const addDevice = useDeviceAdding({
    client,
    project,
    plugins: catalog.plugins,
    canEdit,
    onError: showCommandError,
    onAdded: revealDevices,
  });
  useDeviceDrop({ containerRef: centerRef, project, canEdit, addDevice });

  // Ctrl+Alt+M shows or hides the mixer in the bottom panel (Ableton Live's mixer toggle).
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent): void => {
      if (event.defaultPrevented || !(event.ctrlKey || event.metaKey) || !event.altKey || event.shiftKey)
        return;
      if (event.code !== "KeyM" || isEditableTarget(event.target)) return;
      event.preventDefault();
      if (event.repeat) return;
      updateLayout((current) => ({
        detailCollapsed: false,
        bottomView: current.detailCollapsed || current.bottomView !== "mixer" ? "mixer" : "detail",
      }));
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [updateLayout]);

  return (
    <div className="app" style={layoutCssVariables as CSSProperties}>
      <header className="topbar" aria-label="Transport bar" data-testid="transport-bar">
        <div className="brand">
          <img className="brand-mark" src={appIcon} alt="" draggable={false} data-testid="app-icon" />
          Vibe DAW
        </div>
        <MenuBar
          commands={projectCommands}
          connected={connected}
          canEdit={canEdit}
          onExportAudio={exportDialog.open}
          onPreferences={preferencesDialog.open}
        />
        <Transport
          client={client}
          project={canEdit ? project : null}
          store={transport.store}
          refresh={transport.refresh}
          onError={showCommandError}
          versions={versions}
        />
        <div className="topbar-spacer" />
        <ConnectAiButton client={client} status={status} engineUrl={engineUrl} />
        <ConnectionIndicator status={status} url={engineUrl} />
      </header>

      <div className="workspace" ref={workspaceRef}>
        <BrowserPanel
          collapsed={layout.browserCollapsed}
          width={browserWidth}
          onToggle={() => updateLayout({ browserCollapsed: !layout.browserCollapsed })}
          catalog={catalog}
          connected={connected}
          canEdit={canEdit}
          selectedTrackId={trackEditing.selectedTrackId}
          addDevice={addDevice}
          onError={showCommandError}
        />
        {layout.browserCollapsed ? null : (
          <Splitter
            orientation="vertical"
            label="Resize browser"
            controls={BROWSER_PANEL_ID}
            testId="splitter-browser"
            value={browserWidth}
            min={browserLimits.min}
            max={browserMax}
            direction={1}
            onChange={(value) => updateLayout({ browserWidth: value })}
            onCollapse={() => updateLayout({ browserCollapsed: true })}
          />
        )}
        <div
          className="center"
          ref={centerRef}
          onDoubleClick={(event) => {
            const clip =
              event.target instanceof Element ? event.target.closest("[data-clip-kind='midi']") : null;
            const clipId = clip instanceof HTMLElement ? clip.dataset["clipId"] : undefined;
            if (clipId === undefined) return;
            openClip(clipId);
          }}
          onKeyDown={(event) => {
            // Enter on a focused MIDI clip opens it in the piano roll, like a double-click (T-031).
            if (event.key !== "Enter" || event.defaultPrevented || event.repeat) return;
            if (event.ctrlKey || event.metaKey || event.altKey || event.shiftKey) return;
            const clip = event.target instanceof HTMLElement ? event.target : null;
            if (clip?.dataset["clipKind"] !== "midi") return;
            const clipId = clip.dataset["clipId"];
            if (clipId === undefined) return;
            event.preventDefault();
            openClip(clipId);
            setPianoRollFocusRequest((value) => value + 1);
          }}
        >
          <ControlContexts mixer={mixer} comparison={comparison} projectReplacements={projectReplacements}>
            <ArrangementView
              client={client}
              status={status}
              project={project}
              trackEditing={trackEditing}
              transport={transport}
              onError={showCommandError}
            >
              <div
                className="add-buttons"
                role="group"
                aria-label="Add track"
                onContextMenu={(event) => {
                  event.preventDefault();
                  trackActions.openMenu({ x: event.clientX, y: event.clientY, trackId: null });
                }}
              >
                <button
                  type="button"
                  onClick={() => trackActions.add("midi")}
                  disabled={!canEdit}
                  aria-keyshortcuts="Control+Shift+T"
                  title="Ctrl+Shift+T"
                >
                  Add MIDI track
                </button>
                <button
                  type="button"
                  onClick={() => trackActions.add("audio")}
                  disabled={!canEdit}
                  aria-keyshortcuts="Control+T"
                  title="Ctrl+T"
                >
                  Add audio track
                </button>
                <button
                  type="button"
                  onClick={addReturn}
                  disabled={!canEdit}
                  aria-keyshortcuts="Control+Alt+T"
                  title="Ctrl+Alt+T"
                >
                  Add return track
                </button>
              </div>
            </ArrangementView>
            {layout.detailCollapsed ? null : (
              <Splitter
                orientation="horizontal"
                label="Resize detail view"
                controls={DETAIL_PANEL_ID}
                testId="splitter-detail"
                value={detailHeight}
                min={detailLimits.min}
                max={detailMax}
                direction={-1}
                onChange={(value) => updateLayout({ detailHeight: value })}
                onCollapse={() => updateLayout({ detailCollapsed: true })}
              />
            )}
            <DetailPanel
              collapsed={layout.detailCollapsed}
              height={detailHeight}
              view={layout.bottomView}
              onToggle={() => updateLayout({ detailCollapsed: !layout.detailCollapsed })}
              onViewChange={(view) => updateLayout({ detailCollapsed: false, bottomView: view })}
              mixer={
                <MixerView
                  project={project}
                  canEdit={canEdit}
                  onAddReturn={addReturn}
                  onShowDevices={showDevices}
                />
              }
              versions={
                <VersionsPanel client={client} project={project} canEdit={canEdit} state={versions} />
              }
            >
              {devicesChannelId !== null ? (
                <DeviceChain
                  client={client}
                  project={project}
                  channelId={devicesChannelId}
                  plugins={catalog.plugins}
                  canEdit={canEdit}
                  editors={editorAvailability}
                  transport={transport.store}
                  collapsed={deviceFolding.collapsed}
                  onToggleCollapsed={deviceFolding.toggle}
                  takeFocus={takeDeviceFocusRequest}
                  onClose={() => setDevicesChannelId(null)}
                  onError={showCommandError}
                />
              ) : openClipId === null ? null : (
                <PianoRoll
                  client={client}
                  status={status}
                  project={project}
                  clipId={openClipId}
                  onClose={() => setOpenClipId(null)}
                  onError={showCommandError}
                  takeFocusRequest={takePianoRollFocusRequest}
                  transport={transport.store}
                />
              )}
            </DetailPanel>
          </ControlContexts>
        </div>
      </div>

      {trackMenu === null ? null : (
        <ContextMenu
          x={trackMenu.x}
          y={trackMenu.y}
          label="Track"
          items={trackMenuItems(trackEditing, canEdit, project?.tracks ?? NO_TRACKS, importAudio)}
          onClose={(reason) => trackActions.closeMenu(reason === "cancel")}
        />
      )}
      <TextFieldMenu onError={showCommandError} />

      {pathInput.dialog}
      {unsavedChanges.dialog}
      {recoveryDialog}
      {exportDialog.dialog}
      {preferencesDialog.dialog}

      <footer className="statusbar">
        {message !== null ? (
          <span role="alert" className="statusbar-error">
            {message}
          </span>
        ) : (
          <span>
            {project === null ? "No project open" : `${project.tracks.length} tracks`} ·{" "}
            <span className="statusbar-engine-url">{engineUrl}</span>
          </span>
        )}
      </footer>
    </div>
  );
}
