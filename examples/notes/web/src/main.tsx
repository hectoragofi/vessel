import { createClient, hasWebviewHost } from "@vessel/api";
import { StrictMode } from "react";
import { createRoot } from "react-dom/client";
import { App } from "./App";
import type { Commands, Events } from "./commands";
import { previewHost } from "./preview";
import { NotesStore } from "./store";
import "./styles.css";

const preview = hasWebviewHost() ? null : previewHost(location.search);
if (preview) Object.assign(window, { vesselPreview: preview.controls });

const store = new NotesStore(createClient<Commands, Events>(preview ? { transport: preview.transport } : {}));
void store.load();

addEventListener("beforeunload", (event) => {
  if (store.hasUnsaved()) {
    store.flush();
    event.preventDefault();
  }
});
document.addEventListener("visibilitychange", () => {
  if (document.visibilityState === "hidden") store.flush();
});

createRoot(document.getElementById("root")!).render(
  <StrictMode>
    <App store={store} preview={preview !== null} />
  </StrictMode>,
);
