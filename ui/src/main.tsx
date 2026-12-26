import { StrictMode } from "react";
import { createRoot } from "react-dom/client";
import { App } from "./App";
import { disableBrowserMenu } from "./components/browserMenu";
import { resolveEngineUrl } from "./engine/engineUrl";
import "./theme/tokens.css";
import "./styles.css";

const root = document.getElementById("root");
if (root === null) throw new Error("missing #root element");

disableBrowserMenu();

const engineUrl = resolveEngineUrl(window.location.search, import.meta.env.VITE_ENGINE_URL);

createRoot(root).render(
  <StrictMode>
    <App engineUrl={engineUrl} />
  </StrictMode>,
);
