"use strict";
// Extra views of the web app (loaded after app.js, shares its globals): tabs, Tracks, Best cells, Summary,
// the settings-bar toggle and the driving mode with its numbers over the map.

const right = document.querySelector(".right");
const VIEWS = ["map", "tracks", "best", "summary"];
const fmtDur = (s) => {
  s = Math.max(0, Math.round(s));
  const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60);
  return h ? `${h} h ${String(m).padStart(2, "0")} min` : m ? `${m} min ${String(s % 60).padStart(2, "0")} s` : `${s} s`;
};
const fmtTime = (iso) => (iso ? new Date(iso).toLocaleString() : "");
const techBadge = (t) => `<span class="tech tech-${t}">${t}</span>`;

// ---------- tabs ----------

function setView(v) {
  if (!VIEWS.includes(v)) v = "map";
  right.dataset.view = v;
  for (const b of $("#tabs").children) b.classList.toggle("active", b.dataset.v === v);
  document.querySelector(".content").hidden = v !== "map";
  for (const name of VIEWS.slice(1)) $("#view-" + name).hidden = v !== name;
  if (v === "map") map.invalidateSize();
  if (v === "tracks") loadTracks();
  if (v === "best") showBest();
  if (v === "summary") loadSummary();
}
$("#tabs").onclick = (e) => {
  const b = e.target.closest("button[data-v]");
  if (b) setView(b.dataset.v);
};

// ---------- settings bar and driving mode ----------

function setSide(hidden) {
  document.body.classList.toggle("noside", hidden);
  try { localStorage.setItem("noside", hidden ? "1" : ""); } catch (e) {}
  setTimeout(() => map.invalidateSize(), 50);
}
$("#side-toggle").onclick = () => setSide(!document.body.classList.contains("noside"));

let driveTimer = null;
function setDrive(on) {
  document.body.classList.toggle("drive", on);
  $("#hud").hidden = !on;
  $("#drive").classList.toggle("active", on);
  clearInterval(driveTimer);
  if (on) {
    setView("map");
    setFollow(true, true);
    updateHud();
    loadHudDrive();
    driveTimer = setInterval(updateHud, 1000);
    setTimeout(() => { setFollow(true, true); map.invalidateSize(); }, 80);
  } else {
    setTimeout(() => map.invalidateSize(), 50);
  }
}
$("#drive").onclick = () => setDrive(!document.body.classList.contains("drive"));
$("#hud-exit").onclick = () => setDrive(false);
$("#hud-stop").onclick = async () => {
  if (!confirm("Stop the scan?")) return;
  try { await api("/api/stop", {}); } catch (err) { alert(err.message); }
};

function updateHud() {
  $("#hud-state").textContent = $("#state").textContent;
  $("#hud-state").className = $("#state").className;
  $("#hud-timer").textContent = $("#timer").textContent;
  $("#hud-gps").textContent = $("#gpsbadge").textContent;
  $("#hud-gps").className = $("#gpsbadge").className;
  $("#hud-stop").disabled = !status.running;
  // this run = the scan in progress, else the latest one
  let sid = status.running && status.scan_id ? status.scan_id : 0;
  if (!sid) for (const r of readings.values()) if (r.scan_id > sid) sid = r.scan_id;
  const cells = { "5G": new Set(), "4G": new Set(), "2G": new Set() };
  for (const r of readings.values()) {
    if (r.scan_id === sid) cells[techOf(r)].add(r.cgi ?? `${r.earfcn}:${r.pci}`);
  }
  for (const t of Object.keys(cells)) $("#hud-" + t).textContent = cells[t].size;
  if (Date.now() - hudDriveAt > 20000) loadHudDrive();
}
let hudDriveAt = 0;
async function loadHudDrive() {
  hudDriveAt = Date.now();
  try {
    const t = (await api("/api/tracks"))[0];
    const recent = t && Date.now() - Date.parse(t.end) < 15 * 60 * 1000;
    $("#hud-drive").textContent = recent
      ? `drive: ${t.distance_km} km · ${fmtDur(t.duration_s)}` + (t.max_kmh != null ? ` · max ${Math.round(t.max_kmh)} km/h` : "") +
        ` · cells ${t.cells["5G"]} 5G, ${t.cells["4G"]} 4G, ${t.cells["2G"]} 2G`
      : "";
  } catch (e) { /* keep the last text */ }
}

document.addEventListener("keydown", (e) => {
  if (e.target.closest("input, textarea, select, dialog") || e.ctrlKey || e.metaKey || e.altKey) return;
  if (e.key === "b" || e.key === "B") setSide(!document.body.classList.contains("noside"));
  else if (e.key === "d" || e.key === "D") setDrive(!document.body.classList.contains("drive"));
  else if (e.key === "Escape" && document.body.classList.contains("drive")) setDrive(false);
});

// ---------- tracks ----------

let tracksData = [];
let trackTab = "all";
let trackPath = null;

async function loadTracks() {
  try { tracksData = await api("/api/tracks"); } catch (e) { $("#view-tracks").textContent = e.message; return; }
  renderTracks();
}

function renderTracks() {
  const list = tracksData.filter((t) => trackTab === "all" || t.favorite);
  const rows = list.map((t, i) => `<tr data-key="${esc(t.key)}">` +
    `<td><button type="button" class="star${t.favorite ? " on" : ""}" title="favourite">${t.favorite ? "★" : "☆"}</button></td>` +
    `<td><input class="desc" value="${esc(t.description)}" placeholder="Add description…" maxlength="200"></td>` +
    `<td>${esc(fmtTime(t.start))}</td><td>${esc(fmtDur(t.duration_s))}</td>` +
    `<td>${t.distance_km} km</td><td>${t.mean_kmh ?? ""}${t.max_kmh != null ? " / " + Math.round(t.max_kmh) : ""}</td>` +
    `<td>${t.cells["5G"]}</td><td>${t.cells["4G"]}</td><td>${t.cells["2G"]}</td>` +
    `<td>${t.readings}${t.no_position ? ` <span class="miss" title="readings without a position">(${t.no_position} no position)</span>` : ""}</td>` +
    `<td><button type="button" class="show" data-i="${tracksData.indexOf(t)}">Show on map</button></td></tr>`).join("");
  $("#view-tracks").innerHTML =
    `<div class="view-head"><h2>Tracks</h2>` +
    `<span class="period"><button type="button" data-t="all"${trackTab === "all" ? ' class="active"' : ""}>All</button>` +
    `<button type="button" data-t="fav"${trackTab === "fav" ? ' class="active"' : ""}>★ Favourites</button></span>` +
    `<span class="muted">A track is consecutive scans with less than 10 min between them. Distance and speed come from the positions of the readings (km/h: mean / max).</span></div>` +
    `<div class="table-wrap"><table class="vtable"><thead><tr><th></th><th>Description</th><th>Start</th><th>Duration</th><th>Distance</th>` +
    `<th>km/h mean / max</th><th>${techBadge("5G")}</th><th>${techBadge("4G")}</th><th>${techBadge("2G")}</th><th>Readings</th><th></th></tr></thead>` +
    `<tbody>${rows || '<tr><td colspan="11" class="muted">no tracks yet</td></tr>'}</tbody></table></div>`;
}

$("#view-tracks").onclick = async (e) => {
  const tb = e.target.closest("button[data-t]");
  if (tb) { trackTab = tb.dataset.t; return renderTracks(); }
  const tr = e.target.closest("tr[data-key]");
  if (!tr) return;
  const t = tracksData.find((x) => x.key === tr.dataset.key);
  if (e.target.closest(".star") && t) {
    try {
      const m = await api("/api/tracks/meta", { key: t.key, favorite: !t.favorite });
      t.favorite = !!m.favorite;
      renderTracks();
    } catch (err) { alert(err.message); }
  } else if (e.target.closest(".show") && t) {
    showTrack(t);
  }
};
$("#view-tracks").onchange = async (e) => {
  if (!e.target.classList.contains("desc")) return;
  const tr = e.target.closest("tr[data-key]");
  const t = tracksData.find((x) => x.key === tr.dataset.key);
  try {
    const m = await api("/api/tracks/meta", { key: t.key, description: e.target.value.trim() });
    t.description = m.description || "";
  } catch (err) { alert(err.message); }
};

// the table, the map markers, the route and the heat map keep only the readings of these scans
const chip = document.createElement("span");
chip.className = "chip"; chip.hidden = true;
$("#count").before(chip);
function setTrackFilter(t) {
  trackFilter = t ? new Set(t.scan_ids) : null;
  if (trackPath) { map.removeLayer(trackPath); trackPath = null; }
  chip.hidden = !t;
  if (t) {
    chip.innerHTML = `Track ${esc(t.description || fmtTime(t.start))} <button type="button" title="show every reading again">×</button>`;
    if (t.path.length > 1) trackPath = L.polyline(t.path, { color: "#111", weight: 2, opacity: 0.5, dashArray: "4 6", interactive: false }).addTo(map);
  }
  renderTable();
}
chip.onclick = (e) => { if (e.target.closest("button")) setTrackFilter(null); };
function showTrack(t) {
  setTrackFilter(t);
  setView("map");
  setFollow(false);
  if (t.path.length > 1) map.fitBounds(L.latLngBounds(t.path), { padding: [30, 30] });
}

// ---------- best cells ----------

let bestMap = null, bestMarker = null, bestCircle = null, bestPoint = null;

function showBest() {
  const el = $("#view-best");
  if (!el.dataset.built) {
    el.dataset.built = "1";
    el.innerHTML =
      `<div class="view-head"><h2>Best cells</h2>` +
      `<label>Radius (m) <input id="best-radius" type="number" min="10" max="50000" value="1000"></label>` +
      `<label>Cells per group <input id="best-top" type="number" min="1" max="200" value="10"></label>` +
      `<label>Period <select id="best-since"><option value="">all time</option><option value="3600">1 h</option><option value="86400">1 day</option><option value="604800">1 week</option></select></label>` +
      `<button type="button" id="best-here">My position</button><button type="button" id="best-go" class="primary">Search</button>` +
      `<span class="muted">Click the map to choose the place. Cells with a reading inside the circle, best RSRP of each; Priority = cellReselectionPriority of its own frequency (SIB3 LTE, SIB2 NR).</span></div>` +
      `<div class="best-body"><div id="best-map"></div><div id="best-results" class="table-wrap"></div></div>`;
    bestMap = L.map("best-map");
    L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", { maxZoom: 19,
      attribution: '&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a>' }).addTo(bestMap);
    const c = lastHere || [map.getCenter().lat, map.getCenter().lng];
    bestMap.setView(c, 15);
    bestMap.on("click", (e) => setBestPoint(e.latlng.lat, e.latlng.lng, true, !bestCircle));
    $("#best-go").onclick = () => runBest();
    $("#best-here").onclick = () => { if (lastHere) setBestPoint(lastHere[0], lastHere[1], true, true); };
    $("#best-radius").onchange = () => { drawBestCircle(true); runBest(); };
    $("#best-top").onchange = () => runBest();
    $("#best-since").onchange = () => runBest();
    if (lastHere) setBestPoint(lastHere[0], lastHere[1], true, false);
    else $("#best-results").innerHTML = '<p class="muted">Click the map to choose a place.</p>';
    setTimeout(() => { bestMap.invalidateSize(); if (bestCircle) bestMap.fitBounds(bestCircle.getBounds(), { padding: [10, 10] }); }, 60);
  }
  setTimeout(() => bestMap.invalidateSize(), 30);
}
function drawBestCircle(fit) {
  if (!bestPoint) return;
  const r = Number($("#best-radius").value) || 1000;
  if (!bestMarker) { bestMarker = L.marker(bestPoint).addTo(bestMap); bestCircle = L.circle(bestPoint, { radius: r, color: "#2563eb", weight: 1, fillOpacity: 0.08 }).addTo(bestMap); }
  else { bestMarker.setLatLng(bestPoint); bestCircle.setLatLng(bestPoint).setRadius(r); }
  if (fit) bestMap.fitBounds(bestCircle.getBounds(), { padding: [10, 10] });
}
function setBestPoint(lat, lon, search, fit) {
  bestPoint = [lat, lon];
  drawBestCircle(fit);
  if (search) runBest();
}
async function runBest() {
  if (!bestPoint) return;
  const secs = Number($("#best-since").value);
  const q = new URLSearchParams({ lat: bestPoint[0], lon: bestPoint[1], radius: $("#best-radius").value || 1000, top: $("#best-top").value || 10 });
  if (secs) q.set("since", new Date(Date.now() - secs * 1000).toISOString());
  const out = $("#best-results");
  try {
    const d = await api("/api/best-cells?" + q);
    if (!d.groups.length) { out.innerHTML = '<p class="muted">No readings with an RSRP inside this circle.</p>'; return; }
    out.innerHTML = `<p class="muted">${d.cells} cell(s) in ${d.readings} reading(s)</p>` + d.groups.map((g) =>
      `<h3>${plmnHtml(g.operator === "?" ? "" : g.operator)} ${g.operator === "?" ? "unknown operator" : ""} ${techBadge(g.tech)} <span class="muted">${g.total} cell(s)</span></h3>` +
      `<table class="vtable"><thead><tr><th>Rank</th><th>Cell</th><th>RSRP</th><th>Priority</th><th>Distance</th><th>Date</th><th></th></tr></thead><tbody>` +
      g.cells.map((c) => `<tr data-id="${c.id}"><td>${c.rank}</td><td>${esc(/^\d{3}-/.test(c.cell) ? c.cell : `${g.tech === "2G" ? "ARFCN" : g.tech === "5G" ? "NR-ARFCN" : "EARFCN"} ${c.earfcn} · ${g.tech === "2G" ? "BSIC" : "PCI"} ${c.pci ?? "?"}`)}</td>` +
        `<td style="color:${rsrpColor(c.rsrp)}" class="rsrp">${esc(c.rsrp)}</td><td>${c.priority ?? "–"}</td><td>${c.distance_m} m</td><td>${esc(fmtTime(c.time))}</td>` +
        `<td><button type="button" class="show">Details</button></td></tr>`).join("") + `</tbody></table>`).join("");
  } catch (err) { out.textContent = err.message; }
}
$("#view-best").onclick = (e) => {
  const tr = e.target.closest("tr[data-id]");
  if (tr && e.target.closest(".show")) showDetail(Number(tr.dataset.id));
};

// ---------- summary ----------

async function loadSummary() {
  const el = $("#view-summary");
  let s;
  try { s = await api("/api/summary"); } catch (e) { el.textContent = e.message; return; }
  const kpi = (n, t) => `<div class="kpi"><div class="kpi-n">${n}</div><div class="kpi-t">${t}</div></div>`;
  const maxOp = Math.max(1, ...s.operators.map((o) => o["5G"] + o["4G"] + o["2G"]));
  const bars = s.operators.map((o) => {
    const seg = (t) => (o[t] ? `<span class="seg tech-bg-${t}" style="width:${(o[t] / maxOp) * 100}%" title="${t}: ${o[t]} cells">${o[t]}</span>` : "");
    return `<div class="bar-row"><span class="bar-label">${o.operator === "?" ? "unknown" : plmnHtml(o.operator)}</span><span class="bar">${seg("5G")}${seg("4G")}${seg("2G")}</span></div>`;
  }).join("");
  const maxDay = Math.max(1, ...s.days.map((d) => d.readings));
  const days = s.days.map((d) => `<div class="col" title="${esc(d.date)}: ${d.readings} readings"><span class="colbar" style="height:${(d.readings / maxDay) * 100}%"></span><span class="collabel">${esc(d.date.slice(5))}</span></div>`).join("");
  const scans = s.last_scans.map((c) => {
    const dur = c.finished ? fmtDur((Date.parse(c.finished) - Date.parse(c.started)) / 1000) : "running";
    return `<li><b>#${c.id}</b> ${esc(fmtTime(c.started))} · ${esc(stepLabel(c.band))} · ${c.readings} readings · ${esc(dur)}</li>`;
  }).join("");
  el.innerHTML = `<div class="view-head"><h2>Summary</h2><button type="button" id="sum-refresh">Refresh</button></div>` +
    `<div class="kpis">${kpi(s.readings, "Readings")}${kpi(s.cells, "Cells")}${kpi(s.carriers, "Carriers")}${kpi(s.scans, "Scans")}${kpi(s.tracks, "Tracks")}${kpi(s.work_days, "Days")}</div>` +
    `<div class="sum-grid"><div><h3>Cells by operator and technology</h3>${bars || '<p class="muted">nothing yet</p>'}` +
    `<p class="muted">${techBadge("5G")} ${techBadge("4G")} ${techBadge("2G")} distinct cells (CGI, or carrier + PCI when there is none)</p></div>` +
    `<div><h3>Readings per day</h3><div class="cols">${days}</div></div></div>` +
    `<h3>Last scans</h3><ul class="scanlist">${scans}</ul>`;
  $("#sum-refresh").onclick = loadSummary;
}

// ---------- start ----------

try { if (localStorage.getItem("noside")) setSide(true); } catch (e) {}
