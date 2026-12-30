// Opens the machine's page as a person does, and compares what it shows with
// what the machine reported. Pictures go to /evidence.
import { chromium } from "playwright";

const { NAME: name, PASSWORD: password } = process.env;
const url = "http://127.0.0.1:8080/";
const browser = await chromium.launch();
const wrong = [];
for (const [size, viewport] of Object.entries({ wide: { width: 1440, height: 1000 }, phone: { width: 390, height: 844 } })) {
  const page = await browser.newPage({ viewport, httpCredentials: { username: "visitor", password } });
  page.on("pageerror", (e) => wrong.push(e.message));
  page.on("console", (m) => { if (m.type() === "error") wrong.push(m.text()); });
  await page.goto(url);
  await page.waitForFunction(() => document.body.dataset.phase, null, { timeout: 60_000 });
  await page.waitForTimeout(3000);
  const seen = await page.evaluate(() => ({
    phase: document.body.dataset.phase, status: document.getElementById("status").textContent,
    rounds: document.querySelectorAll(".round").length, records: document.querySelectorAll("#lineage tr").length,
    consoles: [...document.querySelectorAll("#consoles .log")].map((l) => l.childElementCount),
    builder: document.getElementById("builder").childElementCount,
    facts: [...document.querySelectorAll(".facts")].map((l) => l.textContent),
    overflow: document.documentElement.scrollWidth - document.documentElement.clientWidth }));
  const state = await (await page.request.get(`${url}api/state`)).json();
  console.log(name, size, JSON.stringify(seen));
  if (seen.consoles.some((n) => n < 5)) wrong.push(`${size}: a console is empty`);
  if (state.records.length - seen.records > 1) wrong.push(`${size}: ${seen.records} records of ${state.records.length}`);
  if (seen.overflow > 0) wrong.push(`${size}: wider than the screen by ${seen.overflow}`);
  await page.screenshot({ path: `/evidence/${name}-${size}.png`, fullPage: size === "wide" });
  await page.close();
}
await browser.close();
if (wrong.length) {
  console.error(wrong.join("\n"));
  process.exit(1);
}
