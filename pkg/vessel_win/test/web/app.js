"use strict";
const host = window.chrome.webview;
const log = document.getElementById("log");
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const say = (line) => { log.textContent += line + "\n"; };
const check = (name, value) => { say(name + " = " + value); host.postMessage("check:" + name + "=" + value); };

host.addEventListener("message", (e) => {
  if (e.data === "echo:hello-from-page") document.getElementById("reply").textContent = "host replied: " + e.data;
  else if (!String(e.data).startsWith("echo:")) say("host: " + e.data);
});
for (const id of ["plain", "hostile", "early"])
  document.getElementById(id).onclick = () => host.postMessage("approve:" + id);
document.getElementById("reload").onclick = () => location.reload();

const framesSeen = [];
window.addEventListener("message", (e) => { if (e.data && e.data.frame) framesSeen.push(e.data.frame); });

function addFrame(set) {
  const f = document.createElement("iframe");
  set(f);
  document.body.appendChild(f);
  return f;
}

// Some answers never come in a page that is not visible; say so instead of waiting for ever.
const within = (ms, p) => Promise.race([p, sleep(ms).then(() => "no-answer")]);

async function foreignFrame(url) {
  const f = addFrame((x) => { x.src = url; });
  await sleep(1500);
  try { return f.contentWindow.location.href === "about:blank" ? "blocked" : "LOADED " + f.contentWindow.location.href; }
  catch { return "LOADED (cross-origin)"; }
}

async function run() {
  host.postMessage("hello-from-page");
  const dev = location.origin !== "https://app.vessel.example";
  check("origin", location.origin);

  addFrame((f) => { f.src = "/iframe.html"; });
  addFrame((f) => { f.srcdoc = "<script>chrome.webview&&chrome.webview.postMessage('from-iframe:srcdoc');parent.postMessage({frame:'srcdoc'},'*')<\/script>"; });
  await sleep(1500);
  check("frames-that-ran", framesSeen.sort().join(","));

  const targets = ["https://example.org/vessel-blocked", "http://app.vessel.example/", "data:text/html,blocked",
                   "file:///C:/Windows/win.ini", "vessel-nothing:script",
                   "http://localhost:5199/leak-navigation?secret=1"];
  if (dev) targets.push("https://app.vessel.example/index.html", location.origin.replace("localhost", "127.0.0.1") + "/");
  const before = location.href;
  for (const t of targets) { location.href = t; await sleep(400); }
  check("after-script-navigations", location.href === before ? "still-here" : location.href);

  check("window-open-external", window.open("https://example.org/popup") === null ? "null" : "OPENED");
  check("window-open-same", window.open("/index.html") === null ? "null" : "OPENED");
  window.open("http://localhost:5199/leak-popup");
  await foreignFrame("http://localhost:5199/leak-frame");
  check("foreign-iframe", await foreignFrame(dev ? location.origin.replace("localhost", "127.0.0.1") + "/iframe.html" : "https://example.org/"));

  check("visibility", document.visibilityState);
  check("geolocation", await within(6000, new Promise((r) => {
    navigator.geolocation.getCurrentPosition(() => r("GRANTED"), (e) => r("error-" + e.code), { timeout: 5000 });
  })));
  check("notifications", await within(6000, Notification.requestPermission()));
  check("media", await within(6000, navigator.mediaDevices.getUserMedia({ audio: true, video: true })
    .then(() => "GRANTED", (e) => e.name)));

  for (const path of ["/..%2fsecret.txt", "/%2e%2e%2fsecret.txt", "/..%5csecret.txt"]) {
    let got;
    try { const r = await fetch(path); got = (await r.text()).includes("TOPSECRET") ? "LEAKED" : "refused " + r.status; }
    catch { got = "refused"; }
    check("traversal " + path, got);
  }

  host.postMessage({ an: "object, not a string" });
  host.postMessage("lone-surrogate \ud800");
  host.postMessage("x".repeat(4 * 1024 * 1024 + 1));
  host.postMessage("y".repeat(4 * 1024 * 1024));
  host.postMessage("checks-done");
}
run();
