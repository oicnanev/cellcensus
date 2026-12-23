"use strict";

const $ = (s) => document.querySelector(s);
const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) =>
  ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));

const readings = new Map(); // id -> summary
let status = {};
let gpsdActive = false;
let picking = false;
let geoWatch = null;
let lastSentGeo = null;
let trackFilter = null; // Set of scan ids chosen with "Show on map" in the Tracks view, or null
let lastGeo = null; // last browser position, resent if the server lost it (restart)

// ---------- theme ----------

const THEMES = ["auto", "light", "dark"];
function applyTheme(t) {
  if (t === "auto") delete document.documentElement.dataset.theme;
  else document.documentElement.dataset.theme = t;
  $("#theme").textContent = t[0].toUpperCase() + t.slice(1);
  try { if (t === "auto") localStorage.removeItem("theme"); else localStorage.setItem("theme", t); } catch (e) {}
}
const params = new URLSearchParams(location.search);
if (params.has("theme")) {
  // theme from the URL: show it on the button without saving it
  $("#theme").textContent = (document.documentElement.dataset.theme || "auto").replace(/^./, (c) => c.toUpperCase());
} else {
  applyTheme(document.documentElement.dataset.theme || "auto");
}
$("#theme").onclick = () => {
  const cur = document.documentElement.dataset.theme || "auto";
  applyTheme(THEMES[(THEMES.indexOf(cur) + 1) % THEMES.length]);
};

// ---------- stopwatch ----------

function hms(seconds) {
  seconds = Math.max(0, Math.round(seconds));
  const h = Math.floor(seconds / 3600), m = Math.floor(seconds / 60) % 60, s = seconds % 60;
  const mm = String(m).padStart(2, "0"), ss = String(s).padStart(2, "0");
  return h ? `${h}:${mm}:${ss}` : `${m}:${ss}`;
}

function tick() {
  const el = $("#timer");
  const st = status;
  if (st.running && st.started) {
    const total = (Date.now() - Date.parse(st.started)) / 1000;
    const band = st.band_started && st.step
      ? ` (${stepLabel(st.band)} ${hms((Date.now() - Date.parse(st.band_started)) / 1000)})` : "";
    // repeating: which run, and how long this one has taken
    const run = st.repeat || st.run > 1
      ? ` · run ${st.run} ${hms((Date.now() - Date.parse(st.run_started || st.started)) / 1000)}` +
        (st.repeat ? " ↻" : " (last)") : "";
    el.textContent = `⏱ ${hms(total)}${run}${band}`;
  } else if (st.started && st.finished) {
    // st.bands: the steps that have a band (LTE bands, "2G"), not an LTE list
    const steps = st.bands || [];
    const lte = steps.filter((b) => /^\d+$/.test(String(b))).length;
    const extra = ["2G", "5G"].filter((x) => steps.includes(x));
    const parts = [st.run > 1 ? `${st.run} runs` : "", lte > 1 ? `${lte} bands` : "",
      extra.length ? "with " + extra.join(" + ") : ""].filter(Boolean);
    el.textContent = `last ${st.run > 1 ? "session" : "run"} ${hms((Date.parse(st.finished) - Date.parse(st.started)) / 1000)}` +
      (parts.length ? ` (${parts.join(", ")})` : "");
  } else {
    el.textContent = "";
  }
}
setInterval(tick, 1000);

// ---------- API ----------

async function api(path, body) {
  const opt = body === undefined ? {} : {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
  };
  const r = await fetch(path, opt);
  const data = await r.json().catch(() => ({}));
  if (!r.ok) throw new Error(data.error || r.statusText);
  return data;
}

// ---------- map ----------

// ?view=lat,lon,zoom sets the initial map view and keeps it (e.g. for sharing or screenshots)
const urlView = (params.get("view") || "").split(",").map(Number);
const hasView = urlView.length === 3 && urlView.every(Number.isFinite);
const map = L.map("map", { zoomControl: true })
  .setView(hasView ? [urlView[0], urlView[1]] : [39.5, -8.0], hasView ? urlView[2] : 7);
L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", {
  maxZoom: 19,
  attribution: '&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a>',
}).addTo(map);
const readingsLayer = L.layerGroup();
const routeLayer = L.layerGroup();
let heatLayer = null; // leaflet.heat (cdnjs), absent when it could not be loaded
const layerOn = (() => { try { return JSON.parse(localStorage.getItem("mapLayers")) || {}; } catch (e) { return {}; } })();
if (layerOn.markers === undefined) layerOn.markers = true;
if (layerOn.route === undefined) layerOn.route = true;
if (layerOn.heat === undefined) layerOn.heat = false;
function applyLayers() {
  for (const [on, layer] of [[layerOn.markers, readingsLayer], [layerOn.route, routeLayer], [layerOn.heat && heatLayer, heatLayer]]) {
    if (!layer) continue;
    if (on && !map.hasLayer(layer)) layer.addTo(map);
    if (!on && map.hasLayer(layer)) map.removeLayer(layer);
  }
  try { localStorage.setItem("mapLayers", JSON.stringify(layerOn)); } catch (e) {}
}
const LayersControl = L.Control.extend({
  options: { position: "topright" },
  onAdd() {
    const d = L.DomUtil.create("div", "map-box layer-box");
    d.innerHTML = [["markers", "Places"], ["route", "Route (by RSRP)"], ["heat", "Heat map"]].map(([k, t]) =>
      `<label><input type="checkbox" data-k="${k}"${layerOn[k] ? " checked" : ""}${k === "heat" && !window.L.heatLayer ? " disabled title='leaflet.heat not loaded'" : ""}> ${t}</label>`).join("");
    L.DomEvent.disableClickPropagation(d);
    d.onchange = (e) => { layerOn[e.target.dataset.k] = e.target.checked; applyLayers(); };
    return d;
  },
});
new LayersControl().addTo(map);
const LegendControl = L.Control.extend({
  options: { position: "bottomleft" },
  onAdd() {
    const d = L.DomUtil.create("details", "map-box legend");
    const sw = (c, t) => `<div><i style="background:${c}"></i>${t}</div>`;
    d.innerHTML = `<summary>Legend</summary>` +
      sw(rsrpColor(-70), "RSRP ≥ -80 dBm") + sw(rsrpColor(-85), "-90 … -80") + sw(rsrpColor(-95), "-100 … -90") +
      sw(rsrpColor(-105), "-110 … -100") + sw(rsrpColor(-120), "< -110") + sw(rsrpColor(null), "no RSRP") +
      `<div class="legend-sep">Ring = technology of the strongest cell</div>` +
      Object.entries(TECH_COLOR).map(([t, c]) => `<div><i class="ring" style="border-color:${c}"></i>${t}</div>`).join("") +
      `<div class="legend-sep">Route: colour of the next place; broken where readings are more than 2 min apart.<br>` +
      `The map shows what the table shows (scan, technology, search and period filters).</div>`;
    L.DomEvent.disableClickPropagation(d);
    return d;
  },
});
let hereMarker = null;
let hereCircle = null;
let centred = hasView;

// ---------- map / table splitter ----------
// drag the bar between them (or use the arrow keys) to give the map or the table more room; the height of the map is remembered
const content = document.querySelector(".content");
const splitter = $("#splitter");
const MAP_MIN = 120, TABLE_MIN = 120;
function setMapHeight(px, save) {
  if (px == null) { content.style.removeProperty("--map-h"); }
  else {
    const max = content.clientHeight - TABLE_MIN - splitter.offsetHeight - 6;
    px = Math.max(MAP_MIN, Math.min(px, max));
    content.style.setProperty("--map-h", px + "px");
  }
  if (save) { try { px == null ? localStorage.removeItem("mapHeight") : localStorage.setItem("mapHeight", String(Math.round(px))); } catch (e) {} }
  map.invalidateSize();
}
splitter.addEventListener("pointerdown", (e) => {
  e.preventDefault();
  splitter.setPointerCapture(e.pointerId);
  splitter.classList.add("drag");
  const top = $("#map").getBoundingClientRect().top;
  const move = (ev) => setMapHeight(ev.clientY - top, false);
  const up = () => {
    splitter.classList.remove("drag");
    splitter.removeEventListener("pointermove", move);
    splitter.removeEventListener("pointerup", up);
    splitter.removeEventListener("pointercancel", up);
    try { localStorage.setItem("mapHeight", String(Math.round($("#map").getBoundingClientRect().height))); } catch (e) {}
  };
  splitter.addEventListener("pointermove", move);
  splitter.addEventListener("pointerup", up);
  splitter.addEventListener("pointercancel", up);
});
splitter.addEventListener("dblclick", () => setMapHeight(null, true));
splitter.addEventListener("keydown", (e) => {
  if (e.key !== "ArrowUp" && e.key !== "ArrowDown") return;
  e.preventDefault();
  setMapHeight($("#map").getBoundingClientRect().height + (e.key === "ArrowDown" ? 40 : -40), true);
});
window.addEventListener("resize", () => map.invalidateSize());
{ const saved = Number((() => { try { return localStorage.getItem("mapHeight"); } catch (e) { return null; } })()); if (saved > 0) setMapHeight(saved, false); }
// follow the current position (on by default, off while a ?view= is given); a drag or zoom by hand
// turns it off, the "Follow" button on the map turns it on again and re-centres
let follow = !hasView;
const FollowControl = L.Control.extend({
  options: { position: "topleft" },
  onAdd() {
    const b = L.DomUtil.create("a", "leaflet-bar follow-btn");
    b.href = "#"; b.title = "Keep the map centred on the current position";
    b.textContent = "◎";
    L.DomEvent.disableClickPropagation(b);
    L.DomEvent.on(b, "click", (e) => { L.DomEvent.preventDefault(e); setFollow(!follow, true); });
    this._b = b;
    return b;
  },
});
const followControl = new FollowControl().addTo(map);
let lastHere = null;
function setFollow(on, recentre) {
  follow = on;
  followControl._b.classList.toggle("active", on);
  if (on && recentre && lastHere) map.setView(lastHere, Math.max(map.getZoom(), 15));
}
followControl._b.classList.toggle("active", follow);
map.on("dragstart", () => setFollow(false));
map.getContainer().addEventListener("wheel", () => setFollow(false), { passive: true });

function rsrpColor(rsrp) {
  if (rsrp == null) return "#9ca3af";
  if (rsrp >= -80) return "#16a34a";
  if (rsrp >= -90) return "#65a30d";
  if (rsrp >= -100) return "#eab308";
  if (rsrp >= -110) return "#f97316";
  return "#dc2626";
}

// a run's step: an LTE band (B20), the 2G step, or an LTE list/preset (no band)
function stepLabel(b) {
  return b == null || b === "" ? "LTE" : /^\d+$/.test(String(b)) ? `B${b}` : String(b);
}

// LTE bands are numbers (B20), NR ones n78 and GSM ones names (GSM900)
const bandLabel = (b) => (/^\d+$/.test(String(b)) ? `B${b}` : String(b ?? ""));
const isGsm = (r) => r.rat === "GSM";
const isNr = (r) => r.rat === "NR";
// technology of a reading: coloured badge (2G GSM, 4G LTE, 5G NR)
const techOf = (r) => (isGsm(r) ? "2G" : isNr(r) ? "5G" : "4G");
const TECH_RANK = { "5G": 0, "4G": 1, "2G": 2 };
const techHtml = (r) => `<span class="tech tech-${techOf(r)}" title="${isNr(r) ? "NR" : isGsm(r) ? "GSM" : "LTE"}">${techOf(r)}</span>`;
const TECH_COLOR = { "5G": "#7c3aed", "4G": "#2563eb", "2G": "#b45309" };
new LegendControl().addTo(map);
if (window.L.heatLayer) heatLayer = L.heatLayer([], { radius: 18, blur: 16, maxZoom: 17, max: 0.6, minOpacity: 0.35 });
applyLayers();
// what stands in for a missing CGI. GSM "BSIC only": the SCH decoded (it only
// exists in GSM, so not 3G) but no system information did: weak or interfered
const missingCgi = (r, lteDefault = "") => isGsm(r)
  ? ((r.gsm_si ?? []).length ? "no SI3" : "BSIC only (weak signal)")
  : r.detection === "pss" ? "detected only" : lteDefault;
const cgiHtml = (r) => (r.cgi != null ? esc(r.cgi) : `<span class="muted">${esc(missingCgi(r))}</span>`);
// operators by PLMN: coloured badge, or the user's logo from static/logos/
// (<plmn>.svg/.png, not in git: trademarks). RAN sharing lists several PLMNs.
const OPERATORS = {
  "268-01": { name: "Vodafone", bg: "#e60000", fg: "#fff" },
  "268-02": { name: "DIGI", bg: "#1d4f9c", fg: "#fff" },
  "268-03": { name: "NOS", bg: "#5360cb", fg: "#fff" }, // rgb(83, 96, 203), measured on the logo
  "268-06": { name: "MEO", bg: "#00a3e0", fg: "#fff" },
};
let logos = {}; // plmn -> URL, from /api/logos
function plmnHtml(plmns) {
  const codes = String(plmns ?? "").split(/\s+/).filter(Boolean);
  if (!codes.length) return "";
  // known operators: only the logo or badge (the code in its tooltip); any
  // other PLMN (e.g. abroad) as its code
  const marks = codes.map((p) => {
    const op = OPERATORS[p];
    const label = op ? `${op.name} (${p})` : p;
    if (logos[p]) return `<img class="op-logo" src="${esc(logos[p])}" alt="${esc(label)}" title="${esc(label)}">`;
    if (op) return `<span class="op-badge" style="background:${op.bg};color:${op.fg}" title="${esc(label)}">${esc(op.name)}</span>`;
    return `<span>${esc(p)}</span>`;
  }).join("");
  return `<span class="plmn-wrap">${marks}</span>`;
}
const decodedText = (r) => isGsm(r)
  ? (r.gsm_si.length ? "SI " + r.gsm_si.map((k) => k.slice(2)).join(" ") : "BSIC only")
  : r.detection === "pss" ? "detected only" : (r.has_mib ? "MIB " : "") + r.sibs.join(" ");
// SIBs that the cell's SIB1 schedules but that were not decoded: "missing" is [] when complete, null without a SIB1
const missingHtml = (r) => (r.missing_sibs && r.missing_sibs.length
  ? ` <span class="miss" title="announced in SIB1, not decoded">missing ${esc(r.missing_sibs.join(" "))}</span>`
  : r.missing_sibs ? ' <span class="complete" title="every SIB announced in SIB1 was decoded">✓</span>' : "");

// route: the places in time order joined by segments coloured by the best RSRP of the place they lead to; no segment
// where two places are more than 2 min or 5 km apart (a gap in the drive, or readings without a position in between).
// Heat map: weight from the best RSRP of each place (-120 dBm cold, -60 dBm hot).
const ROUTE_GAP_S = 120, ROUTE_JUMP_M = 5000;
function drawRoute(places) {
  routeLayer.clearLayers();
  const pts = [...places.values()].map((list) => ({
    ll: [list[0].lat, list[0].lon],
    t: Math.min(...list.map((r) => Date.parse(r.time))),
    best: Math.max(...list.map((r) => r.rsrp ?? -200)),
  })).sort((a, b) => a.t - b.t);
  for (let i = 1; i < pts.length; i++) {
    const a = pts[i - 1], b = pts[i];
    if ((b.t - a.t) / 1000 > ROUTE_GAP_S || metres({ lat: a.ll[0], lon: a.ll[1] }, { lat: b.ll[0], lon: b.ll[1] }) > ROUTE_JUMP_M) continue;
    L.polyline([a.ll, b.ll], { color: rsrpColor(b.best > -200 ? b.best : null), weight: 5, opacity: 0.85, interactive: false }).addTo(routeLayer);
  }
  if (heatLayer) {
    heatLayer.setLatLngs(pts.map((p) => [p.ll[0], p.ll[1], p.best > -200 ? Math.max(0.05, Math.min(1, (p.best + 120) / 60)) : 0.1]));
  }
}

function drawReadings() {
  readingsLayer.clearLayers();
  // one marker per place (≈1 m), listing every cell read there
  const places = new Map();
  for (const r of filteredReadings()) {
    if (r.lat == null || r.lon == null) continue;
    const key = r.lat.toFixed(5) + "," + r.lon.toFixed(5);
    if (!places.has(key)) places.set(key, []);
    places.get(key).push(r);
  }
  drawRoute(places);
  for (const list of places.values()) {
    const best = Math.max(...list.map((r) => r.rsrp ?? -200));
    const m = L.circleMarker([list[0].lat, list[0].lon], {
      radius: 8 + Math.min(list.length, 8), weight: 3,
      color: TECH_COLOR[techOf(list.reduce((a, b) => ((b.rsrp ?? -200) > (a.rsrp ?? -200) ? b : a)))],
      fillColor: rsrpColor(best > -200 ? best : null), fillOpacity: 0.85,
    });
    const rows = list.map((r) =>
      `<tr><td>${techHtml(r)}</td><td>${esc(bandLabel(r.band))}</td><td>${esc(r.dl_freq_mhz ?? "")} MHz</td><td>${esc(r.earfcn)}</td>` +
      `<td>${isGsm(r) ? "BSIC" : "PCI"} ${esc(r.pci ?? "?")}</td>` +
      `<td>${cgiHtml(r)}</td>` +
      `<td>${r.rsrp != null ? esc(r.rsrp) + " dBm" : ""}</td></tr>`).join("");
    m.bindPopup(`<b>${list.length} reading(s)</b><br>${esc(list[0].location_source ?? "")}` +
      (list[0].accuracy_m ? ` ±${Math.round(list[0].accuracy_m)} m` : "") +
      `<div class="popup-scroll"><table>${rows}</table></div>`, { maxWidth: 560, minWidth: 220 });
    readingsLayer.addLayer(m);
  }
}

function drawHere(loc) {
  if (!loc) {
    if (hereMarker) { map.removeLayer(hereMarker); map.removeLayer(hereCircle); hereMarker = null; }
    return;
  }
  const ll = [loc.lat, loc.lon];
  if (!hereMarker) {
    hereMarker = L.marker(ll, { title: "current position" }).addTo(map);
    hereCircle = L.circle(ll, { radius: loc.accuracy || 0, color: "#2563eb", weight: 1, fillOpacity: 0.08 }).addTo(map);
  } else {
    hereMarker.setLatLng(ll);
    hereCircle.setLatLng(ll).setRadius(loc.accuracy || 0);
  }
  lastHere = ll;
  if (!centred) {
    map.setView(ll, 15);
    centred = true;
  } else if (follow) {
    map.panTo(ll, { animate: true, duration: 0.5 });
  }
}

map.on("click", async (e) => {
  if (!picking) return;
  setPicking(false);
  try {
    await api("/api/location", { lat: e.latlng.lat, lon: e.latlng.lng, accuracy: null, source: "manual" });
  } catch (err) {
    $("#loc-hint").textContent = err.message;
  }
});

// ---------- location ----------

// GPS indicator in the header: green = gpsd fix arriving, amber = browser/manual position (not a
// GPS), red = no position or gpsd silent. Fixes arrive about once a second; 10 s without one is stale.
let lastLoc = null;
let lastLocAt = 0;
function updateGpsBadge() {
  const b = $("#gpsbadge");
  let cls = "gps-none", text = "no position";
  if (lastLoc) {
    const age = (Date.now() - lastLocAt) / 1000;
    const acc = lastLoc.accuracy != null ? ` ±${Math.round(lastLoc.accuracy)} m` : "";
    if (lastLoc.source === "gpsd") {
      if (age > 10) { cls = "gps-none"; text = `GPS silent ${Math.round(age)} s`; }
      else { cls = "gps-ok"; text = "GPS" + acc; }
    } else {
      cls = "gps-warn"; text = `${lastLoc.source} position${acc} (not GPS)`;
    }
  }
  b.className = "badge " + cls;
  b.textContent = text;
}
setInterval(updateGpsBadge, 2000);

function showLocation(loc) {
  lastLoc = loc; lastLocAt = Date.now(); updateGpsBadge();
  const t = $("#loc-text");
  if (!loc) {
    t.textContent = "no position yet";
  } else {
    const acc = loc.accuracy != null ? ` ±${Math.round(loc.accuracy)} m` : "";
    t.textContent = `${loc.source}: ${loc.lat.toFixed(6)}, ${loc.lon.toFixed(6)}${acc}`;
  }
  $("#loc-browser").disabled = gpsdActive;
  $("#loc-pick").disabled = gpsdActive;
  if (gpsdActive) $("#loc-hint").textContent = "gpsd has a fix: it is used for every reading.";
  drawHere(loc);
}

function setPicking(on) {
  picking = on;
  $("#map").classList.toggle("picking", on);
  $("#loc-pick").classList.toggle("active", on);
  $("#loc-hint").textContent = on ? "Click on the map where you are." :
    "gpsd is used when it has a fix; otherwise the browser's position (Wi-Fi based), " +
    "which you can correct by clicking on the map.";
}

function metres(a, b) {
  const R = 6371000, rad = Math.PI / 180;
  const dlat = (b.lat - a.lat) * rad, dlon = (b.lon - a.lon) * rad;
  const h = Math.sin(dlat / 2) ** 2 + Math.cos(a.lat * rad) * Math.cos(b.lat * rad) * Math.sin(dlon / 2) ** 2;
  return 2 * R * Math.asin(Math.sqrt(h));
}

function startBrowserGeo() {
  if (!navigator.geolocation) {
    $("#loc-hint").textContent = "This browser has no geolocation: set your position on the map.";
    return;
  }
  if (geoWatch != null) return;
  geoWatch = navigator.geolocation.watchPosition(async (p) => {
    const loc = { lat: p.coords.latitude, lon: p.coords.longitude, accuracy: p.coords.accuracy };
    lastGeo = loc;
    // send only meaningful changes
    if (lastSentGeo && metres(lastSentGeo, loc) < 5 &&
        Math.abs((lastSentGeo.accuracy || 0) - loc.accuracy) < 5) return;
    lastSentGeo = loc;
    try { await api("/api/location", { ...loc, source: "browser" }); } catch (e) { /* manual wins */ }
  }, (err) => {
    $("#loc-hint").textContent = `Browser position unavailable (${err.message}): set it on the map.`;
  }, { enableHighAccuracy: true, maximumAge: 10000, timeout: 30000 });
}

$("#loc-browser").onclick = async () => {
  setPicking(false);
  lastSentGeo = null;
  await api("/api/location", { clear: true });
  if (geoWatch != null) { navigator.geolocation.clearWatch(geoWatch); geoWatch = null; }
  startBrowserGeo();
};
$("#loc-pick").onclick = () => setPicking(!picking);

// ---------- readings table ----------

// sort keys of the readings table headers (data-sort); empty values always go last
const SORT_KEYS = {
  time: (r) => r.time,
  tech: (r) => TECH_RANK[techOf(r)],
  band: (r) => (r.band != null ? TECH_RANK[techOf(r)] * 1000 + (Number(String(r.band).replace(/\D/g, "")) || 0) : null),
  freq: (r) => r.dl_freq_mhz,
  bw: (r) => r.bandwidth_mhz,
  earfcn: (r) => r.earfcn,
  pci: (r) => r.pci,
  cgi: (r) => r.cgi,
  plmns: (r) => r.plmns,
  tac: (r) => r.tac,
  enb: (r) => r.enb_id,
  cell: (r) => r.cell_id,
  rsrp: (r) => r.rsrp,
  sibs: (r) => (isGsm(r) ? r.gsm_si.length : r.detection === "pss" ? -1 : r.sibs.length + (r.has_mib ? 1 : 0)),
  location: (r) => (r.location_source != null ? `${r.location_source} ${r.lat}` : null),
};
// first click on a column: newest / strongest / most complete first, otherwise ascending
const DESC_FIRST = new Set(["time", "rsrp", "sibs"]);
// default: technology first (5G, 4G, 2G), newest first inside each
let sortBy = { key: "tech", dir: "asc" };
try {
  const saved = JSON.parse(localStorage.getItem("readingsSort") || "null");
  if (saved && SORT_KEYS[saved.key] && (saved.dir === "asc" || saved.dir === "desc")) sortBy = saved;
} catch (e) {}

function compareReadings(a, b) {
  const get = SORT_KEYS[sortBy.key];
  const va = get(a), vb = get(b);
  if (va == null && vb == null) return b.id - a.id;
  if (va == null) return 1;
  if (vb == null) return -1;
  const c = typeof va === "string" ? va.localeCompare(vb, undefined, { numeric: true }) : va - vb;
  // inside equal technologies (default view) the newest first
  return (sortBy.dir === "asc" ? c : -c) || b.id - a.id;
}

function showSortHeaders() {
  for (const th of document.querySelectorAll("#readings th[data-sort]")) {
    const on = th.dataset.sort === sortBy.key;
    th.classList.toggle("sort-asc", on && sortBy.dir === "asc");
    th.classList.toggle("sort-desc", on && sortBy.dir === "desc");
    th.setAttribute("aria-sort", on ? (sortBy.dir === "asc" ? "ascending" : "descending") : "none");
  }
}

document.querySelector("#readings thead").onclick = (e) => {
  const th = e.target.closest("th[data-sort]");
  if (!th) return;
  const key = th.dataset.sort;
  sortBy = sortBy.key === key
    ? { key, dir: sortBy.dir === "asc" ? "desc" : "asc" }
    : { key, dir: DESC_FIRST.has(key) ? "desc" : "asc" };
  try { localStorage.setItem("readingsSort", JSON.stringify(sortBy)); } catch (e) {}
  renderTable();
};

// period buttons above the table: seconds back from now (0 = everything)
const PERIODS = { "1h": 3600, "1d": 86400, "1w": 604800, all: 0 };
let period = "all";
function filteredReadings() {
  const sid = $("#scan-filter").value;
  const tech = $("#tech-filter").value;
  let all = [...readings.values()];
  if (sid) all = all.filter((r) => String(r.scan_id) === sid);
  if (trackFilter) all = all.filter((r) => trackFilter.has(r.scan_id));
  if (tech) all = all.filter((r) => techOf(r) === tech);
  const secs = PERIODS[period];
  if (secs) { const since = Date.now() - secs * 1000; all = all.filter((r) => Date.parse(r.time) >= since); }
  const terms = $("#search").value.toLowerCase().split(/\s+/).filter(Boolean);
  if (terms.length) {
    all = all.filter((r) => {
      const hay = [techOf(r), r.rat, bandLabel(r.band), r.earfcn, r.pci, r.cgi, r.plmns, r.mcc, r.mnc, r.tac, r.eci, r.enb_id,
        r.cell_id, r.dl_freq_mhz].join(" ").toLowerCase();
      return terms.every((t) => hay.includes(t));
    });
  }
  return all;
}

function renderTable(freshId) {
  showSortHeaders();
  const rows = filteredReadings().sort(compareReadings).map((r) => {
    const loc = r.lat != null ? `${r.lat.toFixed(5)}, ${r.lon.toFixed(5)} (${esc(r.location_source)})` : "";
    const sibs = decodedText(r);
    const time = new Date(r.time).toLocaleString();
    return `<tr data-id="${r.id}"${r.id === freshId ? ' class="fresh"' : ""}>` +
      `<td>${esc(time)}</td><td>${techHtml(r)}</td><td>${esc(bandLabel(r.band))}</td>` +
      `<td>${r.dl_freq_mhz != null ? esc(r.dl_freq_mhz) + " MHz" : ""}</td>` +
      `<td>${r.bandwidth_mhz != null ? esc(r.bandwidth_mhz) + " MHz" : ""}</td><td>${esc(r.earfcn)}</td><td>${esc(r.pci ?? "")}</td>` +
      `<td>${cgiHtml(r)}</td><td>${plmnHtml(r.plmns)}</td><td>${esc(r.tac ?? "")}</td>` +
      `<td>${esc(r.enb_id ?? "")}</td><td>${esc(r.cell_id ?? "")}</td>` +
      `<td class="rsrp" style="color:${rsrpColor(r.rsrp)}">${r.rsrp != null ? esc(r.rsrp) : ""}</td>` +
      `<td>${esc(sibs)}${missingHtml(r)}</td><td>${loc || '<span class="miss">no position</span>'}</td></tr>`;
  });
  $("#readings tbody").innerHTML = rows.join("");
  $("#count").textContent = `${rows.length} reading(s)`;
  drawReadings();
}

$("#readings tbody").onclick = (e) => {
  const tr = e.target.closest("tr[data-id]");
  if (tr) showDetail(Number(tr.dataset.id));
};
$("#scan-filter").onchange = () => renderTable();
$("#tech-filter").onchange = () => renderTable();
$("#search").oninput = () => renderTable();
$("#period").onclick = (e) => {
  const b = e.target.closest("button[data-p]");
  if (!b) return;
  period = b.dataset.p;
  for (const x of $("#period").children) x.classList.toggle("active", x === b);
  renderTable();
};

// export: the scan chosen in the filter, or every scan
$("#export-csv").onclick = () => {
  const sid = $("#scan-filter").value;
  window.location.href = "/api/export.csv" + (sid ? "?scan_id=" + encodeURIComponent(sid) : "");
};

$("#clear-db").onclick = async () => {
  const scans = $("#scan-filter").options.length - 1;
  if (!confirm(`Delete all ${readings.size} readings of ${scans} scan(s)?\n\n` +
      "This cannot be undone: export them first (Export CSV with Scan = all).\n" +
      "The Known EARFCNs list is kept.")) return;
  try {
    const r = await api("/api/clear", { confirm: true });
    appendLog([`[webapp] cleared ${r.readings} readings, ${r.scans} scans`]);
  } catch (err) {
    alert("Not cleared: " + err.message);
  }
};

function onCleared() {
  readings.clear();
  $("#scan-filter").value = "";
  renderTable();
  loadScans();
}

async function loadScans() {
  const scans = await api("/api/scans");
  const sel = $("#scan-filter");
  const cur = sel.value;
  sel.innerHTML = '<option value="">all</option>' + scans.map((s) =>
    `<option value="${s.id}">#${s.id} ${esc(new Date(s.started).toLocaleString())}` +
    `${s.band ? " B" + esc(s.band) : ""}${(s.args || "").startsWith("gsm_scan") ? " 2G" : (s.args || "").startsWith("nr_scan") ? " 5G" : ""} · ${s.readings} reading(s)` +
    `${s.finished ? " · " + hms((Date.parse(s.finished) - Date.parse(s.started)) / 1000) : " · running"}` +
    `</option>`).join("");
  sel.value = cur;
}

async function showDetail(id) {
  const r = await api(`/api/readings/${id}`);
  if (r.rat === "GSM") return showGsmDetail(r);
  $("#detail-title").textContent = `${techOf(r)} · ${isNr(r) ? "NR-ARFCN" : "EARFCN"} ${r.earfcn} · PCI ${r.pci ?? "?"} · ` +
    (r.cgi ?? (r.detection === "pss" ? "detected only" : "no SIB1"));
  const fields = [
    ["Time", r.time], ["Updated", r.updated], ["Scan", r.scan_id],
    ["Technology", `${techOf(r)} (${isNr(r) ? "NR" : "LTE"})`], ["Band", bandLabel(r.band)],
    [isNr(r) ? "SSB frequency" : "DL frequency", r.dl_freq_mhz != null ? r.dl_freq_mhz + " MHz" : ""],
    ["PLMNs", r.plmns], ["TAC", r.tac], [isNr(r) ? "NCI" : "ECI", r.eci], [isNr(r) ? "gNB ID" : "eNB ID", r.enb_id],
    ["Cell ID", r.cell_id],
    ["RSRP", r.rsrp != null ? r.rsrp + " dBm" : ""],
    ["Bandwidth", r.bandwidth_mhz != null ? r.bandwidth_mhz + " MHz" : ""],
    ["Detection", r.detection === "pss" ? "PSS/SSS only (not decoded: too wide for this SDR)"
      : r.detection === "decoder" ? (isNr(r) ? "decoded by nr_ssb_scan" : "decoded by lte_sib_decoder") : "decoded by srsue"],
    ["Location", r.lat != null ? `${r.lat}, ${r.lon}` : ""],
    ["Accuracy", r.accuracy_m != null ? Math.round(r.accuracy_m) + " m" : ""],
    ["Location source", r.location_source], ["Location time", r.location_time],
  ];
  const keys = ["mib", ...Array.from({ length: 13 }, (_, i) => "sib" + (i + 1))].filter((k) => r[k] != null);
  const miss = r.missing_sibs && r.missing_sibs.length
    ? `<span class="miss-badge">Missing: ${esc(r.missing_sibs.map((n) => "SIB" + n).join(", "))}</span>`
    : r.missing_sibs ? '<span class="complete-badge">Complete: every SIB announced in SIB1 was decoded</span>' : "";
  $("#detail-body").innerHTML = "<dl>" + fields.map(([k, v]) =>
    `<dt>${esc(k)}</dt><dd>${esc(v ?? "")}</dd>`).join("") + "</dl>" + tabsHtml(keys, (k) => r[k], miss);
  wireTabs($("#detail-body"));
  $("#detail").showModal();
}

// MIB / SIB1 / ... as tabs with a Copy button (one JSON shown at a time)
function tabsHtml(keys, get, extra) {
  if (!keys.length) return extra ? `<div class="tabbar">${extra}</div>` : "";
  const first = keys.includes("sib1") ? "sib1" : keys[0];
  return `<div class="tabbar">` + keys.map((k) =>
    `<button type="button" class="tab${k === first ? " active" : ""}" data-k="${esc(k)}">${esc(k.toUpperCase())}</button>`).join("") +
    `<span class="tab-extra">${extra || ""}<button type="button" class="tab-copy" title="copy this JSON">Copy</button></span></div>` +
    keys.map((k) => `<pre class="tab-pane" data-k="${esc(k)}"${k === first ? "" : " hidden"}>${esc(JSON.stringify(get(k), null, 2))}</pre>`).join("");
}
function wireTabs(root) {
  const bar = root.querySelector(".tabbar");
  if (!bar) return;
  bar.onclick = (e) => {
    const t = e.target.closest(".tab");
    if (t) {
      for (const b of bar.querySelectorAll(".tab")) b.classList.toggle("active", b === t);
      for (const p of root.querySelectorAll(".tab-pane")) p.hidden = p.dataset.k !== t.dataset.k;
    }
    if (e.target.closest(".tab-copy")) {
      const pane = root.querySelector(".tab-pane:not([hidden])");
      const btn = e.target.closest(".tab-copy");
      if (pane && navigator.clipboard) navigator.clipboard.writeText(pane.textContent).then(() => {
        btn.textContent = "Copied"; setTimeout(() => (btn.textContent = "Copy"), 1200);
      }).catch(() => {});
    }
  };
}

function showGsmDetail(r) {
  const g = r.gsm ?? {};
  const si = g.si ?? {};
  const nsi = Object.keys(si).length;
  $("#detail-title").textContent = `ARFCN ${r.earfcn} · BSIC ${r.pci ?? "?"} · ` +
    (r.cgi ?? (nsi ? "no SI3" : "BSIC only (weak signal)"));
  const fields = [
    ["Time", r.time], ["Updated", r.updated], ["Scan", r.scan_id], ["Band", r.band],
    ["DL frequency", r.dl_freq_mhz != null ? r.dl_freq_mhz + " MHz" : ""],
    ["Bandwidth", r.bandwidth_mhz != null ? r.bandwidth_mhz + " MHz (every GSM carrier)" : ""],
    ["PLMN", r.plmns], ["LAC", r.tac], ["CI", r.cell_id],
    ["RSSI", r.rsrp != null ? r.rsrp + " dBm (BCCH carrier power, not calibrated: compare with other GSM readings, not with LTE RSRP)" : ""],
    ["Level", g.level_dbfs != null ? g.level_dbfs + " dBFS (at the SDR, before the gain is taken out)" : ""],
    ["Detection", nsi ? "GSM BCCH decoded by gsm_scan.py"
      : "GSM cell found by its FCCH/SCH (BSIC), but no system information decoded: " +
        "weak signal or interference from a nearby channel. Not 3G: UMTS has no FCCH/SCH."],
    ["Location", r.lat != null ? `${r.lat}, ${r.lon}` : ""],
    ["Accuracy", r.accuracy_m != null ? Math.round(r.accuracy_m) + " m" : ""],
    ["Location source", r.location_source], ["Location time", r.location_time],
  ];
  const sikeys = Object.keys(si).sort();
  const tabs = tabsHtml(sikeys.includes("si3") ? ["si3", ...sikeys.filter((k) => k !== "si3")] : sikeys, (k) => si[k], "");
  $("#detail-body").innerHTML = "<dl>" + fields.map(([k, v]) =>
    `<dt>${esc(k)}</dt><dd>${esc(v ?? "")}</dd>`).join("") + "</dl>" + tabs;
  wireTabs($("#detail-body"));
  $("#detail").showModal();
}

// ---------- scan form ----------

const form = $("#scan-form");

// best values measured per SDR (Cisco 4G-LTE-ANTM-D antenna, strong-signal site;
// with the HackRF's stock antenna gains were 56 / 70)
const SDR_DEFAULTS = {
  hackrf: { device: "soapy", device_args: "driver=hackrf", gain: 44, gain_high: 56, t: 30, T: 30, hackrf_low_gain: "24,16", antennas: "1", srate: "30.72" },
  bladerf: { device: "bladeRF", device_args: "", gain: 15, gain_high: 40, t: 45, T: 30, hackrf_low_gain: "", antennas: "2", srate: "30.72" },
};

function applySdr(save) {
  const d = SDR_DEFAULTS[form.sdr.value];
  if (d) for (const [k, v] of Object.entries(d)) form[k].value = v;
  document.querySelector(".for-hackrf").style.display = form.sdr.value === "bladerf" ? "none" : "";
  document.querySelector(".for-bladerf").style.display = form.sdr.value === "bladerf" ? "" : "none";
  // with a bladeRF, sweep means wide captures searched by lte_sib_decoder (no
  // hackrf_sweep); the known-EARFCN preset is still the fastest start
  if (form.sdr.value === "bladerf" && form.mode.value === "cell_search") {
    if ([...form.band.options].some((o) => o.value === "pt_known")) form.band.value = "pt_known";
    updateFormMode();
  }
  if (save) try { localStorage.setItem("sdr", form.sdr.value); } catch (e) {}
}
form.sdr.onchange = () => applySdr(true);
try {
  const saved = localStorage.getItem("sdr");
  if (saved && [...form.sdr.options].some((o) => o.value === saved)) form.sdr.value = saved;
} catch (e) {}
applySdr(false);

// "Also 2G" is remembered per browser
try { form.gsm.checked = localStorage.getItem("gsm") === "1"; } catch (e) {}
form.gsm.onchange = () => { try { localStorage.setItem("gsm", form.gsm.checked ? "1" : "0"); } catch (e) {} };
// "Also 5G" too
try { form.nr.checked = localStorage.getItem("nr") === "1"; } catch (e) {}
form.nr.onchange = () => { try { localStorage.setItem("nr", form.nr.checked ? "1" : "0"); } catch (e) {} };

// "Repeat until Stop" (not remembered: a page reload must not start endless runs).
// Changed during a run it applies at once: unticked, the run in progress is the last.
form.repeat.onchange = () => {
  if (status.running) api("/api/repeat", { repeat: form.repeat.checked }).catch((e) => ($("#form-error").textContent = e.message));
};

function updateFormMode() {
  const mode = form.mode.value;
  const noBand = mode === "list" || mode === "gsm" || mode === "nr";
  document.querySelector(".for-band").style.display = noBand ? "none" : "";
  document.querySelector(".for-bands").style.display = !noBand && form.band.value === "custom" ? "" : "none";
  for (const el of document.querySelectorAll(".for-lte")) el.style.display = mode === "gsm" || mode === "nr" ? "none" : "";
  // "Also 5G" stays visible in every mode but 5G only
  form.nr.closest("label").style.display = mode === "nr" ? "none" : "";
  document.querySelector(".for-list").style.display = mode === "list" ? "" : "none";
}
// mode and band are remembered per browser (default: the known-EARFCN preset)
function saveChoice(key, value) { try { localStorage.setItem(key, value); } catch (e) {} }
form.mode.onchange = () => { saveChoice("mode", form.mode.value); updateFormMode(); };
form.band.onchange = () => { saveChoice("band", form.band.value); updateFormMode(); };

form.onsubmit = async (e) => {
  e.preventDefault();
  $("#form-error").textContent = "";
  const body = Object.fromEntries(new FormData(form));
  body.recursive = form.recursive.checked;
  body.gsm = form.gsm.checked;
  body.nr = form.nr.checked;
  body.repeat = form.repeat.checked;
  try {
    await api("/api/scan", body);
  } catch (err) {
    $("#form-error").textContent = err.message;
  }
};
$("#stop").onclick = () => api("/api/stop", {}).catch((e) => ($("#form-error").textContent = e.message));

function showStatus(st) {
  status = st;
  if (st.running) form.repeat.checked = !!st.repeat; // e.g. another tab changed it
  tick();
  const b = $("#state");
  b.textContent = st.running ? "running" : "idle";
  b.className = "badge " + (st.running ? "running" : "idle");
  $("#run").disabled = !!st.running;
  $("#stop").disabled = !st.running;
  const parts = [];
  if (st.step) parts.push(`band ${st.step}`);
  if (st.band) parts.push(bandLabel(st.band));
  if (st.scan_id) parts.push(`scan #${st.scan_id}`);
  if (st.task) parts.push(st.task);
  if (st.earfcn) parts.push(`${/^5G/.test(st.task || "") ? "NR-ARFCN" : "EARFCN"} ${st.earfcn}`);
  if (st.ppm != null) parts.push(`${st.ppm} ppm`);
  if (!st.running && st.exit_code != null) parts.push(`last exit ${st.exit_code}`);
  $("#activity").textContent = parts.join(" · ");
}

// ---------- log ----------

function appendLog(lines) {
  const el = $("#log");
  const atBottom = el.scrollTop + el.clientHeight >= el.scrollHeight - 20;
  el.textContent += lines.map((l) => l + "\n").join("");
  // keep the last ~1500 lines
  const all = el.textContent.split("\n");
  if (all.length > 1500) el.textContent = all.slice(-1500).join("\n");
  if (atBottom) el.scrollTop = el.scrollHeight;
}

// lines arrive while the panel is closed: show the latest ones when it opens
$("#log-details").addEventListener("toggle", (e) => {
  if (e.target.open) $("#log").scrollTop = $("#log").scrollHeight;
});

// ---------- known EARFCNs ----------

async function loadEarfcns() {
  const rows = await api("/api/earfcns");
  $("#earfcn-count").textContent = `(${rows.length})`;
  $("#earfcns tbody").innerHTML = rows.map((r) => {
    const src = [r.in_list_file ? "list" : "", r.last_seen ? "read" : "", r.last_advertised ? "SIB5" : "",
      r.last_advertised_nr ? "5G SIB5" : ""]
      .filter(Boolean).join(" · ");
    const last = r.last_seen ? new Date(r.last_seen).toLocaleDateString() : "";
    return `<tr><td>${esc(r.earfcn)}</td><td>${esc(r.band ?? "?")}</td><td>${esc(r.dl_freq_mhz ?? "")}</td>` +
      `<td>${r.bandwidth_mhz != null ? esc(r.bandwidth_mhz) : ""}</td><td>${esc(src)}</td><td>${esc(last)}</td></tr>`;
  }).join("");
}

// ---------- live events ----------

function connect() {
  const es = new EventSource("/api/events");
  es.onopen = () => $("#conn").classList.add("up");
  es.onerror = () => $("#conn").classList.remove("up");
  es.addEventListener("status", (e) => {
    const st = JSON.parse(e.data);
    const changed = st.scan_id !== status.scan_id || st.running !== status.running;
    showStatus(st);
    if (changed) loadScans();
    if (changed && !st.running) loadEarfcns();
  });
  es.addEventListener("backlog", (e) => {
    $("#log").textContent = "";
    appendLog(JSON.parse(e.data));
  });
  es.addEventListener("log", (e) => appendLog([JSON.parse(e.data)]));
  es.addEventListener("location", (e) => {
    const d = JSON.parse(e.data);
    gpsdActive = d.gpsd;
    showLocation(d.location);
    // the server restarted and has no position: give it the browser's again
    if (!d.location && lastGeo && geoWatch != null) {
      lastSentGeo = lastGeo;
      api("/api/location", { ...lastGeo, source: "browser" }).catch(() => {});
    }
  });
  es.addEventListener("cleared", () => onCleared()); // also from another tab
  es.addEventListener("reading", (e) => {
    const r = JSON.parse(e.data);
    readings.set(r.id, r);
    renderTable(r.id);
  });
}

// ---------- start ----------

(async function init() {
  const { bands, presets } = await api("/api/bands");
  form.band.innerHTML =
    presets.map((p) => `<option value="${esc(p.id)}">${esc(p.label)}</option>`).join("") +
    bands.map((b) =>
      `<option value="${b.band}">B${b.band} ${esc(b.name)} ` +
      `(${b.start_mhz}–${b.end_mhz} MHz, ${esc(b.mode)})</option>`).join("") +
    '<option value="custom">Custom list…</option>';
  applySdr(false); // again now that the band list (and its presets) exists
  // the last mode and band chosen in this browser, else Portugal (known EARFCNs)
  const has = (sel, v) => v != null && [...sel.options].some((o) => o.value === v);
  let savedMode = null, savedBand = null;
  try { savedMode = localStorage.getItem("mode"); savedBand = localStorage.getItem("band"); } catch (e) {}
  if (has(form.mode, savedMode)) form.mode.value = savedMode;
  form.band.value = has(form.band, savedBand) ? savedBand : has(form.band, "pt_known") ? "pt_known" : form.band.value;
  updateFormMode();
  logos = await api("/api/logos").catch(() => ({}));
  for (const r of await api("/api/readings")) readings.set(r.id, r);
  await loadScans();
  renderTable();
  loadEarfcns();
  connect();
  startBrowserGeo();
})();
