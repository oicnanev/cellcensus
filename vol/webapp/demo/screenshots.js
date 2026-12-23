// Takes the web app screenshots of doc/ from a server running on the FICTITIOUS demo database
// (make_demo_db.py). Needs Node and Playwright (npm i playwright; npx playwright install chromium).
//
//   python3 make_demo_db.py /tmp/demo.sqlite /tmp/demo_tracks.json
//   python3 ../server.py --port 8081 --db /tmp/demo.sqlite --learned /tmp/demo_learned.json --tracks /tmp/demo_tracks.json &
//   node screenshots.js http://127.0.0.1:8081 ../../../doc
//
// The GPS badge and the run state of the driving-mode picture are set from the page (showLocation /
// showStatus), because a demo server has no GPS and runs nothing: those two pictures show a staged state.
// Optional environment: LEAFLET_CSS, LEAFLET_JS, HEAT_JS (local files instead of cdnjs), HTTPS_PROXY.
const { chromium } = require("playwright");
const base = process.argv[2] || "http://127.0.0.1:8081";
const out = process.argv[3] || ".";
const VIEW = "38.7078,-9.1495,14"; // the demo drive along the riverfront
const HERE = { lat: 38.7060, lon: -9.1447, accuracy: 4, source: "gpsd" };

(async () => {
  const opts = { args: ["--no-sandbox"] };
  if (process.env.HTTPS_PROXY) opts.proxy = { server: process.env.HTTPS_PROXY, bypass: "127.0.0.1,localhost" };
  const browser = await chromium.launch(opts);
  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 }, ignoreHTTPSErrors: true,
    userAgent: "CellCensus-docs-screenshots/1.0" });
  const page = await ctx.newPage();
  const local = { css: process.env.LEAFLET_CSS, js: process.env.LEAFLET_JS, heat: process.env.HEAT_JS };
  if (local.js) {
    await page.route("**/cdnjs.cloudflare.com/**", (r) => {
      const u = r.request().url();
      if (u.includes("/images/")) return r.fulfill({ path: require("path").join(require("path").dirname(local.css), "images", u.split("/").pop()) });
      r.fulfill({ path: u.endsWith(".css") ? local.css : u.includes("heat") ? local.heat : local.js });
    });
  }
  page.on("pageerror", (e) => console.error("page error:", e));
  const shot = async (name) => { await page.waitForTimeout(2500); await page.evaluate((h) => showLocation(h), HERE); await page.screenshot({ path: `${out}/${name}.png` }); console.log(name); };

  await page.goto(`${base}/?view=${VIEW}&theme=light`);
  await page.waitForTimeout(1500);
  await page.evaluate((h) => showLocation(h), HERE);
  await page.evaluate(() => { document.querySelector("#splitter") && setMapHeight && setMapHeight(470); });
  await shot("webapp");

  await page.click('#tabs [data-v=tracks]');
  await shot("webapp-tracks");

  await page.click('#tabs [data-v=best]');
  await page.waitForTimeout(800);
  await page.evaluate(() => {
    bestMap.setView([38.7078, -9.1385], 15);
    const p = bestMap.latLngToContainerPoint([38.7078, -9.1385]);
    bestMap.fire("click", { latlng: bestMap.containerPointToLatLng(p), containerPoint: p });
  });
  await shot("webapp-best");

  await page.click('#tabs [data-v=summary]');
  await shot("webapp-summary");

  await page.click('#tabs [data-v=map]');
  await page.evaluate(() => {
    // a run in progress: the demo server runs nothing, so stage the state the header and the HUD read
    showStatus({ running: true, started: new Date(Date.now() - 14 * 60 * 1000 - 20000).toISOString(), scan_id: 7,
      band: null, task: "4G", repeat: true, run: 1 });
  });
  await page.keyboard.press("d");
  await page.evaluate((h) => { showLocation(h); setFollow(true, true); map.setView([h.lat, h.lon], 15); }, HERE);
  await shot("webapp-drive");
  await browser.close();
})();
