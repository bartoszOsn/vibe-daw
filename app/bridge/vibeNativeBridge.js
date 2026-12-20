// Vibe DAW desktop bridge (T-035). The desktop app (app/src/Main.cpp) injects this script into its WebView as a
// JUCE user script, which runs before the UI's own scripts and after JUCE has defined window.__JUCE__.backend.
// It defines window.vibeNative (contract: ui/src/shell/vibeNative.ts):
//   ping(nonce)                           -> Promise<{ pong: string, app: string, version: string }>
//   chooseAudioFile()                     -> Promise<string | null>  native "open file" dialog (audio files)
//   chooseProjectToOpen()                 -> Promise<string | null>  native folder dialog (<name>.vibe)
//   chooseProjectSaveLocation(suggested)  -> Promise<string | null>  native save dialog (<name>.vibe)
//   onFilesDropped(listener)              -> unsubscribe function; listener({ paths, x?, y? }) for files dropped
//                                            from the operating system on the window (absolute paths)
// The dialogs only return paths: the UI then sends the engine command (clip.importAudio, project.open,
// project.save) over the WebSocket JSON-RPC bridge, like every other state change.
//
// Native functions use JUCE's low-level protocol (juce_gui_extra/native/javascript/index.js): emit
// "__juce__invoke" { name, params, resultId } and wait for "__juce__complete" { promiseId, result }.
// Result ids start high so they never collide with JUCE's own helper module, should the UI ever load it.
// Keep this file free of at-signs and under 16 KB: CMake embeds it as one C++ string literal (configure_file).
(function () {
  "use strict";
  var juce = window.__JUCE__;
  var backend = juce && juce.backend;
  if (
    !backend ||
    typeof backend.emitEvent !== "function" ||
    typeof backend.addEventListener !== "function" ||
    window.vibeNative !== undefined
  )
    return;

  var pending = new Map();
  var nextResultId = 1000000000;

  backend.addEventListener("__juce__complete", function (event) {
    var id = event && event.promiseId;
    var resolve = pending.get(id);
    if (resolve === undefined) return;
    pending.delete(id);
    resolve(event.result);
  });

  function invoke(name, params) {
    return new Promise(function (resolve) {
      var resultId = nextResultId++;
      pending.set(resultId, resolve);
      backend.emitEvent("__juce__invoke", { name: name, params: params, resultId: resultId });
    });
  }

  function pathOrNull(value) {
    return typeof value === "string" && value !== "" ? value : null;
  }

  var dropListeners = new Set();
  backend.addEventListener("vibeNativeDrop", function (event) {
    var paths = event && Array.isArray(event.paths) ? event.paths.filter(pathOrNull) : [];
    if (paths.length === 0) return;
    var drop = { paths: paths };
    if (typeof event.x === "number" && typeof event.y === "number") {
      drop.x = event.x;
      drop.y = event.y;
    }
    dropListeners.forEach(function (listener) {
      try {
        listener(drop);
      } catch (error) {
        console.error("vibeNative drop listener failed", error);
      }
    });
  });

  var bridge = Object.freeze({
    version: 1,
    ping: function (nonce) {
      return invoke("vibeNative_ping", [nonce === undefined ? "" : String(nonce)]);
    },
    chooseAudioFile: function () {
      return invoke("vibeNative_chooseAudioFile", []).then(pathOrNull);
    },
    chooseProjectToOpen: function () {
      return invoke("vibeNative_chooseProjectToOpen", []).then(pathOrNull);
    },
    chooseProjectSaveLocation: function (suggestedPath) {
      return invoke("vibeNative_chooseProjectSaveLocation", [pathOrNull(suggestedPath) || ""]).then(pathOrNull);
    },
    onFilesDropped: function (listener) {
      dropListeners.add(listener);
      return function () {
        dropListeners.delete(listener);
      };
    },
  });

  Object.defineProperty(window, "vibeNative", { value: bridge, enumerable: true });
})();
