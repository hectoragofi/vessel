import react from "@vitejs/plugin-react";
import { defineConfig, type Plugin } from "vite";

// Added to the built page only: Vite's dev server needs inline scripts.
const CSP =
  "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self'; font-src 'self'; " +
  "connect-src 'none'; base-uri 'none'; form-action 'none'";

const csp: Plugin = {
  name: "vessel-csp",
  apply: "build",
  transformIndexHtml: () => [
    { tag: "meta", attrs: { "http-equiv": "Content-Security-Policy", content: CSP }, injectTo: "head-prepend" },
  ],
};

export default defineConfig({
  base: "./",
  plugins: [react(), csp],
  build: { modulePreload: { polyfill: false }, assetsInlineLimit: 0 },
});
