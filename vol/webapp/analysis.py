"""Views over the readings database for the web app: tracks (drives), best cells around a point, summary.

Pure functions on an open sqlite3 connection (row_factory = sqlite3.Row), so they can be tested on a database
without the server. Technology names as in the page: 5G (rat NR), 4G (LTE, rat NULL), 2G (GSM).
"""
import json
import math
import os
from datetime import datetime, timezone

TRACK_GAP_S = 600       # a pause longer than this between scans starts a new track
STEP_GAP_S = 120        # two positions further apart in time than this are not joined (distance, speed)
STEP_JUMP_M = 5000      # ... or in space
MIN_SPEED_DT = 5        # speeds from steps shorter than this are noise (position jitter over a short time)
MAX_SPEED_KMH = 250
PATH_POINTS = 400       # points of a track's path sent to the page

TECH_ORDER = ("5G", "4G", "2G")


def tech_of(rat):
    return "5G" if rat == "NR" else "2G" if rat == "GSM" else "4G"


def parse_time(s):
    """ISO 8601 text (as readings_db.now() writes it) -> aware datetime, or None"""
    if not s:
        return None
    try:
        t = datetime.fromisoformat(str(s).replace("Z", "+00:00"))
    except ValueError:
        return None
    return t if t.tzinfo else t.replace(tzinfo=timezone.utc)


def metres(lat1, lon1, lat2, lon2):
    rad = math.pi / 180
    dlat, dlon = (lat2 - lat1) * rad, (lon2 - lon1) * rad
    h = math.sin(dlat / 2) ** 2 + math.cos(lat1 * rad) * math.cos(lat2 * rad) * math.sin(dlon / 2) ** 2
    return 2 * 6371000 * math.asin(math.sqrt(h))


def cell_key(r):
    """identity of a cell: its CGI, else carrier + PCI (readings without a SIB1)"""
    return r["cgi"] or "%s:%s:%s" % (tech_of(r["rat"]), r["earfcn"], r["pci"])


def operator_of(r):
    """first PLMN of the reading ('268-01'), or MCC-MNC, or '?'"""
    plmns = (r["plmns"] or "").split()
    if plmns:
        return plmns[0]
    if r["mcc"] is not None and r["mnc"] is not None:
        return "%s-%02d" % (r["mcc"], int(r["mnc"])) if str(r["mnc"]).isdigit() else "%s-%s" % (r["mcc"], r["mnc"])
    return "?"


# ---------- tracks ----------

def load_meta(path):
    try:
        with open(path) as f:
            d = json.load(f)
        return d if isinstance(d, dict) else {}
    except (OSError, ValueError):
        return {}


def save_meta(path, key, description=None, favorite=None):
    meta = load_meta(path)
    m = meta.setdefault(key, {})
    if description is not None:
        m["description"] = str(description)[:200]
    if favorite is not None:
        m["favorite"] = bool(favorite)
    if not m.get("description") and not m.get("favorite"):
        meta.pop(key, None)  # nothing worth keeping
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        json.dump(meta, f)
    os.replace(tmp, path)
    return meta.get(key, {})


def track_stats(rows):
    """distance (m), covered time (s), max and mean speed (km/h) from readings (any order) with a position.
    One position per place and time; steps with a long gap or a jump are left out."""
    seen, pts = set(), []
    for r in sorted((r for r in rows if r["lat"] is not None), key=lambda r: r["time"]):
        t = parse_time(r["time"])
        key = (round(r["lat"], 5), round(r["lon"], 5))
        if t is None or key in seen:
            continue
        seen.add(key)
        pts.append((t.timestamp(), r["lat"], r["lon"]))
    dist = covered = 0.0
    speeds = []
    for (t1, la1, lo1), (t2, la2, lo2) in zip(pts, pts[1:]):
        dt, d = t2 - t1, metres(la1, lo1, la2, lo2)
        if dt <= 0 or dt > STEP_GAP_S or d > STEP_JUMP_M:
            continue
        dist += d
        covered += dt
        if dt >= MIN_SPEED_DT and d / dt * 3.6 <= MAX_SPEED_KMH:
            speeds.append(d / dt * 3.6)
    step = max(1, len(pts) // PATH_POINTS)
    return {
        "distance_km": round(dist / 1000, 2),
        "max_kmh": round(max(speeds), 1) if speeds else None,
        "mean_kmh": round(dist / covered * 3.6, 1) if covered else None,
        "path": [[round(p[1], 5), round(p[2], 5)] for p in pts[::step]],
    }


def tracks(conn, meta_path):
    """drives, newest first: consecutive scans with less than TRACK_GAP_S between one's end and the next's start"""
    scans = [dict(r) for r in conn.execute("SELECT id, started, finished, band FROM scans ORDER BY started, id")]
    readings = {}
    for r in conn.execute("SELECT scan_id, time, rat, cgi, earfcn, pci, lat, lon FROM readings"):
        readings.setdefault(r["scan_id"], []).append(r)
    meta = load_meta(meta_path)
    groups, last_end = [], None
    for s in scans:
        start = parse_time(s["started"])
        rs = readings.get(s["id"], [])
        times = [t for t in (parse_time(r["time"]) for r in rs) if t]
        end = max([t for t in [parse_time(s["finished"])] + times if t] or [start])
        if start is None:
            continue
        if last_end is None or (start - last_end).total_seconds() > TRACK_GAP_S:
            groups.append({"scans": [], "start": start, "end": end})
        g = groups[-1]
        g["scans"].append(s)
        g["end"] = max(g["end"], end)
        last_end = g["end"]
    out = []
    for g in groups:
        rows = [r for s in g["scans"] for r in readings.get(s["id"], [])]
        cells = {t: set() for t in TECH_ORDER}
        for r in rows:
            cells[tech_of(r["rat"])].add(cell_key(r))
        key = g["scans"][0]["started"]
        m = meta.get(key, {})
        d = {
            "key": key, "scan_ids": [s["id"] for s in g["scans"]],
            "start": g["start"].isoformat(), "end": g["end"].isoformat(),
            "duration_s": int((g["end"] - g["start"]).total_seconds()),
            "readings": len(rows), "no_position": sum(1 for r in rows if r["lat"] is None),
            "cells": {t: len(c) for t, c in cells.items()},
            "description": m.get("description", ""), "favorite": bool(m.get("favorite")),
        }
        d.update(track_stats(rows))
        out.append(d)
    out.reverse()
    return out


# ---------- best cells around a point ----------

def reselection_priority(rat, sib2, sib3):
    """cellReselectionPriority of the cell's own frequency: SIB3 (LTE) or SIB2 (NR), serving frequency info; else None"""
    raw = sib2 if rat == "NR" else sib3 if rat != "GSM" else None
    if not raw:
        return None
    try:
        doc = json.loads(raw) if isinstance(raw, str) else raw
    except ValueError:
        return None

    def find(node, want):
        if isinstance(node, dict):
            for k, v in node.items():
                if k.lower() == want:
                    return v
            for v in node.values():
                f = find(v, want)
                if f is not None:
                    return f
        elif isinstance(node, list):
            for v in node:
                f = find(v, want)
                if f is not None:
                    return f
        return None

    serving = find(doc, "cellreselectionservingfreqinfo")
    p = find(serving, "cellreselectionpriority") if serving is not None else None
    return p if isinstance(p, (int, float)) and not isinstance(p, bool) else None


def best_cells(conn, lat, lon, radius_m, since=None, top=10):
    """cells with a reading within radius_m of the point, grouped by operator and technology, ranked by their best RSRP"""
    dlat = radius_m / 111320.0
    dlon = radius_m / (111320.0 * max(0.1, math.cos(lat * math.pi / 180)))
    q = ("SELECT id, time, rat, cgi, plmns, mcc, mnc, earfcn, pci, band, rsrp, lat, lon, sib2, sib3 FROM readings "
         "WHERE lat BETWEEN ? AND ? AND lon BETWEEN ? AND ? AND rsrp IS NOT NULL")
    args = [lat - dlat, lat + dlat, lon - dlon, lon + dlon]
    if since:
        q += " AND time >= ?"
        args.append(since)
    best = {}
    n = 0
    for r in conn.execute(q, args):
        d = metres(lat, lon, r["lat"], r["lon"])
        if d > radius_m:
            continue
        n += 1
        k = (operator_of(r), tech_of(r["rat"]), cell_key(r))
        if k not in best or r["rsrp"] > best[k]["rsrp"]:
            best[k] = {"id": r["id"], "cell": cell_key(r), "rsrp": r["rsrp"], "time": r["time"], "band": r["band"],
                       "earfcn": r["earfcn"], "pci": r["pci"], "distance_m": round(d),
                       "priority": reselection_priority(r["rat"], r["sib2"], r["sib3"]), "plmns": r["plmns"]}
    groups = {}
    for (op, tech, _), c in best.items():
        groups.setdefault((op, tech), []).append(c)
    out = []
    for (op, tech), cells in sorted(groups.items(), key=lambda kv: (kv[0][0], TECH_ORDER.index(kv[0][1]))):
        cells.sort(key=lambda c: -c["rsrp"])
        for i, c in enumerate(cells, 1):
            c["rank"] = i
        out.append({"operator": op, "tech": tech, "total": len(cells), "cells": cells[:top]})
    return {"readings": n, "cells": len(best), "groups": out}


# ---------- summary ----------

def summary(conn, meta_path):
    rows = conn.execute("SELECT scan_id, time, rat, cgi, earfcn, pci, plmns, mcc, mnc FROM readings").fetchall()
    cells, carriers, days, per_op = set(), set(), {}, {}
    for r in rows:
        t, k = tech_of(r["rat"]), cell_key(r)
        cells.add(k)
        carriers.add((t, r["earfcn"]))
        day = (r["time"] or "")[:10]
        if day:
            days[day] = days.get(day, 0) + 1
        per_op.setdefault(operator_of(r), {x: set() for x in TECH_ORDER})[t].add(k)
    scans = conn.execute(
        "SELECT s.id, s.started, s.finished, s.band, (SELECT COUNT(*) FROM readings r WHERE r.scan_id = s.id) AS readings "
        "FROM scans s ORDER BY s.id DESC LIMIT 10").fetchall()
    total_scans = conn.execute("SELECT COUNT(*) FROM scans").fetchone()[0]
    return {
        "readings": len(rows), "cells": len(cells), "carriers": len(carriers), "scans": total_scans,
        "work_days": len(days), "tracks": len(tracks(conn, meta_path)),
        "operators": [{"operator": op, **{t: len(v[t]) for t in TECH_ORDER}} for op, v in
                      sorted(per_op.items(), key=lambda kv: -sum(len(x) for x in kv[1].values()))],
        "days": [{"date": d, "readings": n} for d, n in sorted(days.items())],
        "last_scans": [dict(s) for s in scans],
    }
