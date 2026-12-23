"use strict";
// An iframe (and one nested inside it) tries to talk to the host. Nothing may arrive.
const nested = window.parent !== window.top;
const kind = nested ? "nested" : "same-origin";
if (window.chrome && window.chrome.webview) window.chrome.webview.postMessage("from-iframe:" + kind);
window.top.postMessage({ frame: kind }, "*");
if (!nested) {
  const f = document.createElement("iframe");
  f.src = "iframe.html";
  document.body.appendChild(f);
}
