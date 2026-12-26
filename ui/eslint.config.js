// @ts-check
import js from "@eslint/js";
import reactHooks from "eslint-plugin-react-hooks";
import globals from "globals";
import tseslint from "typescript-eslint";

/** T-025 AC2: engine traffic goes through the typed client (src/engine/rpcClient.ts) only. */
const rawWebSocketMessage =
  "Use EngineClient (src/engine/rpcClient.ts): raw WebSocket use bypasses the typed client and the UI-to-MCP parity check (T-025).";

export default tseslint.config(
  { ignores: ["dist/", "test-results/", "playwright-report/"] },
  js.configs.recommended,
  ...tseslint.configs.strict,
  {
    files: ["src/**/*.{ts,tsx}", "e2e/menuPage/**/*.tsx"],
    languageOptions: { globals: globals.browser },
    plugins: { "react-hooks": reactHooks },
    rules: reactHooks.configs.recommended.rules,
  },
  {
    files: ["src/**/*.{ts,tsx}"],
    ignores: ["src/engine/rpcClient.ts"],
    rules: {
      "no-restricted-globals": ["error", { name: "WebSocket", message: rawWebSocketMessage }],
      "no-restricted-properties": [
        "error",
        ...["globalThis", "window", "self"].map((object) => ({
          object,
          property: "WebSocket",
          message: rawWebSocketMessage,
        })),
      ],
    },
  },
  {
    files: ["e2e/**/*.ts", "manual/**/*.ts", "test/**/*.ts", "scripts/**/*.ts", "*.config.{ts,js}"],
    languageOptions: { globals: globals.node },
  },
);
