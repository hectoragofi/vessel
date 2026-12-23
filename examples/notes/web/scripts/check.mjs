// Headless browser check of the built app: `pnpm check`. It saves screenshots in test-output/.
// Needs Playwright's headless shell: `pnpm exec playwright-core install chromium-headless-shell`.
import { createServer } from "node:http";
import { readFile, mkdir } from "node:fs/promises";
import { extname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { chromium } from "playwright-core";

const web = fileURLToPath(new URL("..", import.meta.url));
const dist = join(web, "dist"), out = join(web, "test-output");
await mkdir(out, { recursive: true });
const types = { ".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".svg": "image/svg+xml" };
const server = createServer(async (req, res) => {
  const path = new URL(req.url, "http://x").pathname.replace(/^\/some\/folder\//, "");
  try {
    const body = await readFile(join(dist, path || "index.html"));
    res.writeHead(200, { "content-type": types[extname(path || "index.html")] }).end(body);
  } catch { res.writeHead(404).end(); }
});
await new Promise((r) => server.listen(0, "127.0.0.1", r));
const base = `http://127.0.0.1:${server.address().port}/some/folder/`;

const browser = await chromium.launch({ headless: true });
let failed = 0;
const check = (name, ok, extra = "") => { if (!ok) failed++; console.log(`${ok ? "ok  " : "FAIL"} ${name} ${extra}`); };

for (const [width, scheme] of [[1100, "light"], [1100, "dark"], [480, "light"], [480, "dark"]]) {
  const tag = `${width}-${scheme}`;
  console.log(`--- ${tag}`);
  const context = await browser.newContext({ viewport: { width, height: 720 }, colorScheme: scheme });
  const page = await context.newPage();
  const problems = [];
  page.on("console", (m) => ["error", "warning"].includes(m.type()) && problems.push(m.text()));
  page.on("pageerror", (e) => problems.push(String(e)));
  page.on("requestfailed", (r) => problems.push("request failed " + r.url()));
  page.on("response", (r) => r.status() >= 400 && problems.push(`${r.status()} ${r.url()}`));
  const narrow = width < 600;
  const shot = async (name) => { await page.waitForTimeout(300); await page.screenshot({ path: join(out, `${tag}-${name}.png`) }); };
  const status = (text) => page.getByTestId("status").filter({ hasText: new RegExp(`^${text}$`) }).waitFor({ timeout: 5000 });
  const disk = (path) => page.evaluate((p) => window.vesselPreview.read(p), path);
  const box = () => page.getByRole("textbox", { name: /^Text of/ });
  const item = (title) => page.locator(".item").filter({ has: page.locator(".title", { hasText: title }) }).first();
  const overflow = () => page.evaluate(() => document.documentElement.scrollWidth - innerWidth);
  const back = async () => narrow && page.getByRole("button", { name: "Back to notes" }).click();

  await page.goto(base);
  await item("Ideas").waitFor();
  await shot("01-list");
  await item("Ideas").click();
  await status("Saved");
  await shot("02-editor");

  await back();
  await page.getByRole("button", { name: "New note" }).click();
  await page.getByRole("textbox", { name: "Note name" }).fill("Trip plan");
  await shot("03-naming");
  await page.keyboard.press("Enter");
  await status("Saved");
  check("create", (await disk("Trip plan.md")) === "# Trip plan\n\n");
  check("editor focused after create", await box().evaluate((e) => e === document.activeElement));

  const top = (await box().boundingBox()).y;
  await page.keyboard.type("Book the night train.");
  await status("Edited");
  await status("Saved");
  check("autosave", (await disk("Trip plan.md"))?.endsWith("Book the night train."));
  await shot("04-saved");
  check("back button only when narrow", (await page.locator(".back").isVisible()) === narrow);
  check("no box around the editor", (await box().evaluate((e) => getComputedStyle(e).outlineStyle)) === "none");

  await page.evaluate(() => window.vesselPreview.failSaves(true));
  await page.keyboard.type(" Pack light.");
  await status("Not saved");
  check("failed save keeps text", (await box().inputValue()).endsWith("Pack light."));
  check("failed save does not move text", (await box().boundingBox()).y === top);
  await shot("05-failed");
  await page.evaluate(() => window.vesselPreview.failSaves(false));
  await page.getByRole("button", { name: "Try again" }).click();
  await status("Saved");
  check("retry saves", (await disk("Trip plan.md"))?.endsWith("Pack light."));

  await page.evaluate(() => window.vesselPreview.change("Trip plan.md", "# Trip plan\n\nAn agent rewrote this."));
  await status("Updated");
  check("outside change to a clean note shows", (await box().inputValue()).includes("agent rewrote"));

  await box().press("Control+End");
  await page.keyboard.type(" My own line.");
  await page.evaluate(() => window.vesselPreview.change("Trip plan.md", "# Trip plan\n\nThe agent changed it again."));
  await status("File changed");
  await page.waitForTimeout(1200);
  check("conflict: file untouched", (await disk("Trip plan.md")).endsWith("changed it again."));
  check("conflict: owner text kept", (await box().inputValue()).endsWith("My own line."));
  check("conflict does not move text", (await box().boundingBox()).y === top);
  await page.getByText("Show the new version").click();
  await shot("06-conflict");
  await page.getByRole("button", { name: "Keep both" }).click();
  await status("Saved");
  check("keep both", (await disk("Trip plan (my edits).md"))?.endsWith("My own line."));
  await shot("07-kept-both");
  await page.getByRole("button", { name: "Dismiss" }).click();

  await page.getByRole("button", { name: "Delete note" }).click();
  const undo = page.getByRole("button", { name: "Undo" });
  await undo.waitFor();
  check("delete", (await disk("Trip plan.md")) === null);
  await page.waitForTimeout(100);
  check("undo has focus", await undo.evaluate((e) => e === document.activeElement));
  await shot("08-deleted");
  const toast = await page.locator(".toast").boundingBox(), note = await page.locator(".preview").boundingBox();
  check("toast clear of preview notice", toast.y + toast.height <= note.y, `${toast.y + toast.height} <= ${note.y}`);
  await page.keyboard.press("Enter");
  await status("Saved").catch(() => {});
  await page.waitForTimeout(300);
  check("undo", (await disk("Trip plan.md"))?.endsWith("changed it again."));
  check("no sideways scroll", (await overflow()) <= 0, String(await overflow()));

  // A change that sends no event is caught by the stale save.
  await page.goto(base);
  await item("Ideas").click();
  await status("Saved");
  await page.evaluate(() => window.vesselPreview.change("ideas.md", "Changed with no event.", false));
  await box().press("Control+End");
  await page.keyboard.type("Typed over it.");
  await status("File changed");
  check("stale save opens the panel", await page.getByText("This file changed elsewhere").isVisible());
  check("stale save leaves the file", (await disk("ideas.md")) === "Changed with no event.");
  await shot("11-stale");
  page.once("dialog", (d) => d.accept());

  // Keyboard only: fresh page, arrows, Enter, Escape, Delete.
  await page.goto(base);
  await item("Ideas").waitFor();
  const focused = () => page.evaluate(() => document.activeElement?.querySelector(".title")?.textContent ?? document.activeElement?.tagName);
  await page.keyboard.press("Tab");
  await page.keyboard.press("Tab");
  check("tab reaches the list", (await focused()) === "Ideas", await focused());
  await page.keyboard.press("ArrowDown");
  check("arrow moves", (await focused()) === "Groceries", await focused());
  await shot("09-focus");
  await page.keyboard.press("Enter");
  await status("Saved");
  check("enter opens into editor", (await focused()) === "TEXTAREA");
  await page.keyboard.press("Escape");
  await page.waitForTimeout(100);
  check("escape returns to list", (await focused()) === "Groceries", await focused());
  await page.keyboard.press("Delete");
  await undo.waitFor();
  check("delete key", (await disk("groceries.md")) === null);
  await page.keyboard.press("Control+n");
  check("ctrl+n names a note", await page.getByRole("textbox", { name: "Note name" }).evaluate((e) => e === document.activeElement).catch(() => false));
  await page.keyboard.press("Escape");

  for (const state of ["empty", "error", "slow"]) {
    await page.goto(`${base}?state=${state}`);
    if (state === "empty") await page.getByText("No notes yet").waitFor();
    if (state === "error") await page.getByText("Couldn't load your notes").waitFor();
    if (state === "slow") await page.waitForTimeout(600);
    await shot(`10-${state}`);
    if (state === "error") {
      await page.getByRole("button", { name: "Try again" }).click();
      await item("Ideas").waitFor();
      check("error: retry loads", true);
    }
  }
  check("no console errors, CSP reports or failed requests", problems.length === 0, problems.join(" | "));
  await context.close();
}

// Reduced motion turns the panel animations off.
const context = await browser.newContext({ reducedMotion: "reduce" });
const page = await context.newPage();
await page.goto(base);
await page.locator(".item").first().click();
await page.getByRole("button", { name: "Delete note" }).click();
await page.locator(".toast").waitFor();
check("reduced motion", (await page.locator(".toast").evaluate((e) => getComputedStyle(e).animationName)) === "none");
await browser.close();
server.close();
console.log(failed ? `${failed} FAILED` : "all passed");
process.exit(failed ? 1 : 0);
