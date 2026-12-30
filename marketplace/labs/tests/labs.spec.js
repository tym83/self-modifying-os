// Every exercise is solved the way a learner would, and first left as it is
// given: a check has to refuse that and accept the solution.
import { expect, test } from "@playwright/test";

const errors = [];
test.beforeEach(async ({ page, baseURL }) => {
  errors.length = 0;
  page.on("pageerror", (e) => errors.push(e.message));
  page.on("console", (m) => { if (m.type() === "error") errors.push(m.text()); });
  await page.route("**/*", (route) => {
    if (new URL(route.request().url()).origin === new URL(baseURL).origin) return route.continue();
    errors.push(`asked another host: ${route.request().url()}`);
    return route.abort();
  });
});
test.afterEach(() => expect(errors).toEqual([]));

const press = (page, name) => page.getByRole("button", { name, exact: true }).click();
const records = (page) => page.locator("#lineage tr");
const verdict = (page) => page.locator("#verdict");

async function open(page, id) {
  await page.goto(`/lab/#${id}`);
  await expect(page.locator("body")).toHaveAttribute("data-ready", "true");
}
async function start(page) {
  await press(page, "Start the machine");
  await expect(records(page)).not.toHaveCount(0);
}
async function until(page, text) {
  for (let i = 0; i < 40; i++) {
    if (await records(page).filter({ hasText: text }).count()) return;
    await press(page, "To the next record");
    await expect(page.getByRole("button", { name: "Check", exact: true })).toBeEnabled();
  }
  throw new Error(`no record ${text}`);
}
async function minutes(page, n) {
  for (let i = 0; i < n; i++) {
    await press(page, "1 minute on");
    await expect(page.getByRole("button", { name: "Check", exact: true })).toBeEnabled();
  }
}
async function check(page, text) {
  await press(page, "Check");
  await expect(verdict(page)).toHaveText(text);
}
const card = (page, kernel) => page.locator("#kernels article").filter({ has: page.getByRole("heading", { name: kernel, exact: true }) });

test("replace all three kernels", async ({ page }) => {
  await open(page, "cycle");
  await start(page);
  await minutes(page, 9);
  await check(page, "graph-b still runs generation 1.");
  await press(page, "Start over");
  await press(page, "Add a change");
  await page.getByLabel("Kernel of change 3").selectOption("graph-b");
  await page.getByLabel("Change 3", { exact: true }).selectOption("graph-rule");
  await start(page);
  await minutes(page, 11);
  await check(page, "Done.");
  await expect(page.locator("#exercises")).toContainText("(done)");
});

test("win back trust", async ({ page }) => {
  await open(page, "trust");
  await start(page);
  await minutes(page, 10);
  await check(page, "graph-b, the author of the rejected change, is not forgiven yet.");
  await press(page, "Start over");
  await press(page, "Add a change");
  await start(page);
  await minutes(page, 10);
  await check(page, "Done.");
});

test("the witness stops answering", async ({ page }) => {
  await open(page, "silent");
  await start(page);
  await minutes(page, 5);
  await check(page, /was decided, and not aborted/);
  await press(page, "Start over");
  await start(page);
  await until(page, "ROUND");
  const witness = page.locator("#kernels article").filter({ hasText: "witness" });
  await witness.getByRole("button", { name: /^Freeze/ }).click();
  await expect(witness).toHaveClass("frozen");
  await until(page, "DECISION abort");
  await check(page, "Done.");
});

test("the leader halts in the middle", async ({ page }) => {
  await open(page, "leader");
  await start(page);
  await until(page, "ROUND");
  await check(page, "Nobody took the lead from a silent leader yet.");
  await press(page, "Halt time");
  await expect(card(page, "time")).toHaveClass("halted");
  await until(page, "leader silent");
  await until(page, "DECISION");
  await check(page, "Done.");
});

test("a heartbeat is not enough", async ({ page }) => {
  await open(page, "probation");
  await start(page);
  await until(page, "rolled back");
  await minutes(page, 1);
  await check(page, /its heartbeat with it/);
  await press(page, "Start over");
  await page.getByLabel("Change 1", { exact: true }).selectOption("mask-spin");
  await start(page);
  await until(page, "rolled back");
  await minutes(page, 1);
  await check(page, "Done.");
});

test("the same change twice is refused", async ({ page }) => {
  await open(page, "cycle");
  await page.getByLabel("Kernel of change 1").selectOption("graph");
  await page.getByLabel("Change 1", { exact: true }).selectOption("graph-rule");
  await press(page, "Start the machine");
  await expect(verdict(page)).toHaveText("The same change of the same kernel is in the list twice.");
});

for (const path of ["/lab/", "/handbook/", "/handbook/design.html"]) {
  test(`${path} fits the screen`, async ({ page }) => {
    await page.goto(path);
    if (path === "/lab/") await start(page);
    const [content, screen] = await page.evaluate(() => [document.documentElement.scrollWidth, document.documentElement.clientWidth]);
    expect(content).toBeLessThanOrEqual(screen);
  });
}
