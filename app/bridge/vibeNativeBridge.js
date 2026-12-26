// Vibe DAW desktop bridge (T-035). The desktop app (app/src/Main.cpp) injects this script into its WebView as a
// JUCE user script, which runs before the UI's own scripts and after JUCE has defined window.__JUCE__.backend.
// It defines window.vibeNative (contract: ui/src/shell/vibeNative.ts):
//   ping(nonce)                           -> Promise<{ pong: string, app: string, version: string }>
//   chooseAudioFile()                     -> Promise<string | null>  native "open file" dialog (audio files)
//   chooseProjectToOpen()                 -> Promise<string | null>  native folder dialog (<name>.vibe)
//   chooseProjectSaveLocation(suggested)  -> Promise<string | null>  native save dialog (<name>.vibe)
//   chooseExportLocation(suggested, fmt)  -> Promise<string | null>  native save dialog for Export Audio (T-085);
//                                            fmt "wav" or "mp3", the path always ends in .wav / .mp3
//   appInfo                               -> { version: string, channel: "production" | "staging" } (T-221)
//   openDevTools()                        -> Promise<boolean>  only in a staging app that can open them (T-221)
//   readClipboardText()                   -> Promise<string>  the text on the clipboard, "" if there is none (T-157)
//   onFilesDropped(listener)              -> unsubscribe function; listener({ paths, x?, y? }) for files dropped
//                                            from the operating system on the window (absolute paths)
// The dialogs only return paths: the UI then sends the engine command (clip.importAudio, project.open,
// project.save, export.audio) over the WebSocket JSON-RPC bridge, like every other state change.
//
// The staging app also sends the engine's warnings and errors, which go to the page's console (T-221).
//
// Native functions use JUCE's low-level protocol (juce_gui_extra/native/javascript/index.js): emit
// "__juce__invoke" { name, params, resultId } and wait for "__juce__complete" { promiseId, result }.
// Result ids start high so they never collide with JUCE's own helper module, should the UI ever load it.
//
// T-096: every payload of ours crossing the bridge (native function arguments and results, the drop event, the
// vibeShell events) is a JSON string whose text is pure ASCII, non-ASCII characters written as \uXXXX escapes
// (vibe/app/WebViewJson.h; the UI's copy is ui/src/shell/asciiJson.ts). JUCE's Linux WebView backend asserts on
// non-ASCII bytes in its messages and may mangle them.
// Keep this file ASCII-only, free of at-signs and under 16 KB: CMake embeds it as one C++ string literal
// (configure_file) and rejects non-ASCII characters.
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

  // A lone UTF-16 surrogate cannot be decoded as JSON by the app: replace it with U+FFFD.
  function wellFormed(text) {
    return text.replace(
      /[\ud800-\udbff][\udc00-\udfff]|[\ud800-\udfff]/g,
      function (match) {
        return match.length === 2 ? match : "\ufffd";
      },
    );
  }

  // value as JSON text with every character outside ASCII escaped as \uXXXX (pairs above U+FFFF).
  function toAsciiJson(value) {
    var json = JSON.stringify(
      value === undefined ? null : value,
      function (key, item) {
        return typeof item === "string" ? wellFormed(item) : item;
      },
    );
    return json.replace(/[\u0080-\uffff]/g, function (character) {
      return "\\u" + ("000" + character.charCodeAt(0).toString(16)).slice(-4);
    });
  }

  // A payload from the app: JSON text (see toAsciiJson); null if it cannot be read.
  function fromAppJson(payload) {
    if (typeof payload !== "string") return null;
    try {
      return JSON.parse(payload);
    } catch (error) {
      console.error("vibeNative: unreadable payload from the app", error);
      return null;
    }
  }

  var pending = new Map();
  var nextResultId = 1000000000;

  backend.addEventListener("__juce__complete", function (event) {
    var id = event && event.promiseId;
    var resolve = pending.get(id);
    if (resolve === undefined) return;
    pending.delete(id);
    resolve(fromAppJson(event.result));
  });

  function invoke(name, params) {
    return new Promise(function (resolve) {
      var resultId = nextResultId++;
      pending.set(resultId, resolve);
      backend.emitEvent("__juce__invoke", {
        name: name,
        params: params.map(toAsciiJson),
        resultId: resultId,
      });
    });
  }

  function pathOrNull(value) {
    return typeof value === "string" && value !== "" ? value : null;
  }

  var dropListeners = new Set();
  backend.addEventListener("vibeNativeDrop", function (payload) {
    var event = fromAppJson(payload);
    var paths =
      event && Array.isArray(event.paths) ? event.paths.filter(pathOrNull) : [];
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

  // T-221: set by the app just before this script (vibe/app/NativeBridge.h, appInfoScript).
  var appInfo = window.__vibeAppInfo || {};
  var isStaging = appInfo.channel === "staging";

  function clockTime(milliseconds) {
    var time = new Date(milliseconds);
    return (
      time.toTimeString().slice(0, 8) +
      "." +
      ("00" + time.getMilliseconds()).slice(-3)
    );
  }

  if (isStaging) {
    backend.addEventListener("vibeEngineLog", function (payload) {
      var log = fromAppJson(payload);
      if (!log || !Array.isArray(log.entries)) return;
      log.entries.forEach(function (entry) {
        var again =
          entry.repeats > 0 ? " (and " + entry.repeats + " more times)" : "";
        var line =
          "[engine] " + clockTime(entry.time) + " " + entry.text + again;
        if (entry.level === "warning") console.warn(line);
        else console.error(line);
      });
      if (log.dropped > 0)
        console.warn(
          "[engine] " +
            log.dropped +
            " more messages left out: too many at once",
        );
    });
    // The app keeps what happened before.
    backend.emitEvent("vibeEngineLogReady", {});
  }

  var bridge = {
    version: 1,
    appInfo: Object.freeze({
      version: String(appInfo.version),
      channel: isStaging ? "staging" : "production",
    }),
    ping: function (nonce) {
      return invoke("vibeNative_ping", [
        nonce === undefined ? "" : String(nonce),
      ]);
    },
    chooseAudioFile: function () {
      return invoke("vibeNative_chooseAudioFile", []).then(pathOrNull);
    },
    chooseProjectToOpen: function () {
      return invoke("vibeNative_chooseProjectToOpen", []).then(pathOrNull);
    },
    chooseProjectSaveLocation: function (suggestedPath) {
      return invoke("vibeNative_chooseProjectSaveLocation", [
        pathOrNull(suggestedPath) || "",
      ]).then(pathOrNull);
    },
    chooseExportLocation: function (suggestedPath, format) {
      return invoke("vibeNative_chooseExportLocation", [
        pathOrNull(suggestedPath) || "",
        format === "mp3" ? "mp3" : "wav",
      ]).then(pathOrNull);
    },
    readClipboardText: function () {
      return invoke("vibeNative_readClipboardText", []).then(function (text) {
        return pathOrNull(text) || "";
      });
    },
    onFilesDropped: function (listener) {
      dropListeners.add(listener);
      return function () {
        dropListeners.delete(listener);
      };
    },
  };
  if (isStaging && appInfo.devTools === true)
    bridge.openDevTools = function () {
      return invoke("vibeNative_openDevTools", []).then(function (opened) {
        return opened === true;
      });
    };

  Object.defineProperty(window, "vibeNative", {
    value: Object.freeze(bridge),
    enumerable: true,
  });
})();
