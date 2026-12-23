import react from "@vitejs/plugin-react";
import { defineConfig, type Plugin } from "vite";

// The Content-Security-Policy says what the page may load: only its own files. It can't reach
// other sites. Don't loosen it without knowing why.
const CSP =
  "default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self'; font-src 'self'; " +
  "connect-src 'none'; base-uri 'none'; form-action 'none'";

// `vessel dev` needs a little more for hot reload: inline code, and a socket back to this PC.
const DEV_CSP =
  "default-src 'none'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; " +
  "img-src 'self'; font-src 'self'; connect-src 'self' ws://127.0.0.1:*; base-uri 'none'; form-action 'none'";

const csp: Plugin = {
  name: "csp",
  transformIndexHtml: (_html, context) => [
    {
      tag: "meta",
      attrs: { "http-equiv": "Content-Security-Policy", content: context.server ? DEV_CSP : CSP },
      injectTo: "head-prepend",
    },
  ],
};

export default defineConfig({
  base: "./",
  plugins: [react(), csp],
  build: { modulePreload: { polyfill: false }, assetsInlineLimit: 0 },
});
