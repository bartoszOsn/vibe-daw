// T-096: payloads the UI sends to the desktop app over JUCE's WebView bridge are JSON text with only ASCII
// characters; everything outside ASCII is written as a \uXXXX escape (UTF-16 surrogate pairs above U+FFFF). On
// Linux, JUCE's WebKitGTK backend passes each message to the app as JSON and rebuilds a juce::String from its raw
// UTF-8 bytes, which asserts on non-ASCII bytes and may mangle them. The app decodes the text
// (app/include/vibe/app/WebViewJson.h); app/bridge/vibeNativeBridge.js has the same encoder for window.vibeNative.

/** Replaces lone UTF-16 surrogates (which the app could not decode) with U+FFFD. */
function wellFormed(text: string): string {
  return text.replace(/[\ud800-\udbff][\udc00-\udfff]|[\ud800-\udfff]/g, (match) =>
    match.length === 2 ? match : "\ufffd",
  );
}

/** `value` as JSON text containing only ASCII characters. `undefined` becomes `null`. */
export function toAsciiJson(value: unknown): string {
  const json = JSON.stringify(value ?? null, (_key, item: unknown) =>
    typeof item === "string" ? wellFormed(item) : item,
  );
  return json.replace(
    /[\u0080-\uffff]/g,
    (character) => `\\u${character.charCodeAt(0).toString(16).padStart(4, "0")}`,
  );
}
