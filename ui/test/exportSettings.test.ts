// T-085: settings of the Export Audio dialog - default path, export.audio params (only the chosen format's, ADR-103)
// and the result text.
import type { ExportAudioResult } from "@vibe-daw/schema";
import { describe, expect, it } from "vitest";
import {
  defaultExportPath,
  defaultExportSettings,
  describeExportResult,
  exportParams,
  formatDuration,
  nonFiniteWarning,
  withDefaultExportExtension,
  withExportExtension,
} from "../src/export/exportSettings";

const loop = { enabled: false, start: 4, length: 8 };

describe("T-085 export dialog settings", () => {
  it("T-085 AC1 the default file sits next to the project folder and is named after the project", () => {
    expect(defaultExportPath("/home/me/Music/My Song.vibe", "My Song", "wav")).toBe(
      "/home/me/Music/My Song.wav",
    );
    expect(defaultExportPath("/home/me/Music/My Song.vibe/", undefined, "mp3")).toBe(
      "/home/me/Music/My Song.mp3",
    );
    expect(defaultExportPath("C:\\Users\\me\\Music\\Beat.vibe", "Beat", "mp3")).toBe(
      "C:\\Users\\me\\Music\\Beat.mp3",
    );
    expect(defaultExportPath(undefined, undefined, "wav")).toBe("");
  });

  it("T-085 AC1 switching the format switches a .wav/.mp3 extension only", () => {
    expect(withExportExtension("/a/Song.wav", "mp3")).toBe("/a/Song.mp3");
    expect(withExportExtension("/a/Song.MP3", "wav")).toBe("/a/Song.wav");
    expect(withExportExtension("/a/Song", "mp3")).toBe("/a/Song");
  });

  it("T-085 AC1 a file name without an extension gets the format's extension, as in the native dialog", () => {
    expect(withDefaultExportExtension("/a/Song", "wav")).toBe("/a/Song.wav");
    expect(withDefaultExportExtension("/a/Song.", "mp3")).toBe("/a/Song.mp3");
    expect(withDefaultExportExtension("C:\\Music.d\\Beat", "mp3")).toBe("C:\\Music.d\\Beat.mp3");
    expect(withDefaultExportExtension("/a.b/Song", "mp3")).toBe("/a.b/Song.mp3");
    // An existing extension is kept, even a wrong one: the engine refuses it with its own message.
    expect(withDefaultExportExtension("/a/Song.wav", "wav")).toBe("/a/Song.wav");
    expect(withDefaultExportExtension("/a/Song.flac", "mp3")).toBe("/a/Song.flac");

    const mp3 = exportParams({ ...defaultExportSettings(loop, " /a/Song "), format: "mp3" });
    expect(mp3.ok && mp3.params.path).toBe("/a/Song.mp3");
    expect(exportParams(defaultExportSettings(loop, "/a/folder/"))).toEqual({
      ok: false,
      error: "Enter a file name after the folder.",
    });
  });

  it("T-085 AC1 WAV params carry bit depth and dither but no MP3 fields", () => {
    const settings = { ...defaultExportSettings(loop, "/a/x.wav"), bitDepth: "16" as const, dither: true };
    expect(exportParams(settings)).toEqual({
      ok: true,
      params: {
        path: "/a/x.wav",
        format: "wav",
        sampleRate: 48000,
        bitDepth: "16",
        dither: true,
        range: "song",
        normalize: false,
      },
    });
    // 32-bit float is never dithered: dither is not sent.
    const float = exportParams({ ...settings, bitDepth: "32f" });
    expect(float.ok && float.params.dither).toBe(undefined);
  });

  it("T-085 AC1 MP3 params carry bit rate and tags but no WAV fields", () => {
    const settings = {
      ...defaultExportSettings(loop, " /a/x.mp3 "),
      format: "mp3" as const,
      sampleRate: 44100 as const,
      bitrate: 192 as const,
      title: " Summer Song ",
      artist: "",
      dither: true,
      range: "loop" as const,
      normalize: true,
    };
    expect(exportParams(settings)).toEqual({
      ok: true,
      params: {
        path: "/a/x.mp3",
        format: "mp3",
        sampleRate: 44100,
        bitrate: 192,
        title: "Summer Song",
        range: "loop",
        normalize: true,
      },
    });
  });

  it("T-085 a custom range sends start/end in beats (default: the loop) and is checked first", () => {
    const settings = { ...defaultExportSettings(loop, "/a/x.wav"), range: "custom" as const };
    expect(settings.start).toBe("4");
    expect(settings.end).toBe("12");
    const result = exportParams(settings);
    expect(result.ok && [result.params.start, result.params.end, result.params.range]).toEqual([
      4,
      12,
      undefined,
    ]);
    expect(exportParams({ ...settings, end: "4" }).ok).toBe(false);
    expect(exportParams({ ...settings, start: "-1" }).ok).toBe(false);
    expect(exportParams({ ...settings, start: "" }).ok).toBe(false);
    expect(exportParams({ ...settings, path: "  " })).toEqual({
      ok: false,
      error: "Enter the path of the file to write.",
    });
  });

  it("T-085 AC1 the result line shows length and peak", () => {
    const base: ExportAudioResult = {
      path: "/a/x.wav",
      format: "wav",
      sampleRate: 48000,
      channels: 2,
      lengthSamples: 48000 * 62.5,
      tailSeconds: 0,
      gainDb: 0,
      peakDb: -3.24,
      dither: false,
      nonFiniteSamples: 0,
    };
    const result: ExportAudioResult = { ...base, bitDepth: "24" };
    expect(formatDuration(62.5)).toBe("1:02.500");
    expect(describeExportResult(result)).toBe("Length 1:02.500 · Peak -3.2 dBFS · 24-bit WAV, 48 kHz");
    expect(
      describeExportResult({
        ...base,
        format: "mp3",
        bitrate: 320,
        sampleRate: 44100,
        lengthSamples: 44100,
        gainDb: 2.04,
        peakDb: -200,
      }),
    ).toBe("Length 0:01.000 · Peak silent · MP3 320 kbps, 44.1 kHz · normalized +2.0 dB");
    expect(nonFiniteWarning(result)).toBeNull();
    expect(nonFiniteWarning({ ...result, nonFiniteSamples: 3 })).toContain("3 invalid samples");
  });
});
