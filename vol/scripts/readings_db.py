#!/usr/bin/env python3
# Readings database: one row per cell reading (EARFCN + PCI at a place and time),
# with location, cell global identity (CGI) and signal strength, plus every
# field of the legacy per-EARFCN "cells" table (band, time, rsrp, mib, sib1-13).
#
# CLI:
#   readings_db.py -d <db> new-scan [--band B] [--ppm P] [--args "..."]   -> prints scan id
#   readings_db.py -d <db> set-ppm <scan_id> <ppm>
#   readings_db.py -d <db> end-scan <scan_id>
import argparse
import json
import math
import os
import sqlite3
import sys
from datetime import datetime, timezone

SIBS = ["sib%d" % i for i in range(1, 14)]

SCHEMA = """
CREATE TABLE IF NOT EXISTS scans (
    id INTEGER PRIMARY KEY,
    started TEXT NOT NULL,
    finished TEXT,
    band INTEGER,
    ppm REAL,
    args TEXT
);
CREATE TABLE IF NOT EXISTS readings (
    id INTEGER PRIMARY KEY,
    scan_id INTEGER REFERENCES scans(id),
    time TEXT NOT NULL,             -- first decoded message, UTC ISO 8601
    updated TEXT NOT NULL,          -- last update, UTC ISO 8601
    earfcn INTEGER NOT NULL,
    band TEXT,
    dl_freq_mhz REAL,
    pci INTEGER,
    mcc TEXT,
    mnc TEXT,
    plmns TEXT,                     -- all PLMNs in SIB1, e.g. "268-01 268-03"
    tac INTEGER,
    eci INTEGER,                    -- 28-bit E-UTRAN cell identity
    enb_id INTEGER,                 -- eci >> 8
    cell_id INTEGER,                -- eci & 0xff
    cgi TEXT,                       -- MCC-MNC-ECI of the first PLMN
    rsrp REAL,                      -- dBm; GSM: RSSI of the BCCH carrier (see gsm_rssi)
    rsrp_cal INTEGER,               -- 1: rsrp corrected with the per-band offsets (README 78); NULL: raw
    bandwidth_mhz REAL,             -- from the MIB, or estimated by the sweep
    detection TEXT,                 -- srsue or decoder (decoded), pss (sync signals only), gsm
    rat TEXT,                       -- NULL = LTE; GSM: earfcn = ARFCN, pci = BSIC, tac = LAC,
                                    -- cell_id = CI, cgi = MCC-MNC-LAC-CI
    gsm TEXT,                       -- GSM: BSIC, level, system information (JSON)
    lat REAL,
    lon REAL,
    accuracy_m REAL,
    location_source TEXT,           -- gpsd, browser or manual
    location_time TEXT,
    mib TEXT,
    %s
);
CREATE INDEX IF NOT EXISTS readings_scan ON readings(scan_id);
""" % ",\n    ".join("%s TEXT" % s for s in SIBS)


def now():
    return datetime.now(timezone.utc).isoformat(timespec="seconds")


# columns added after the first release: added to older databases on connect
MIGRATIONS = [("readings", "bandwidth_mhz", "REAL"), ("readings", "detection", "TEXT"),
              ("readings", "rat", "TEXT"), ("readings", "gsm", "TEXT"), ("readings", "rsrp_cal", "INTEGER")]

# LTE RSRP of lte_sib_decoder (README 78): srsRAN measures it after an unnormalised FFT, so it grows with the
# channel width (about 6 dB per doubling, i.e. 20*log10 of the FFT size); the width term is taken out and a
# per-band offset (helpers/rsrp_offsets_lte.json, measured against the Securcube) is added
LTE_RSRP_OFFSETS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "helpers", "rsrp_offsets_lte.json")
FFT_SIZE = {6: 128, 15: 256, 25: 512, 50: 1024, 75: 1536, 100: 2048}  # by PRB


def lte_rsrp_offsets():
    """{"20": -31.7, ...}: dB added per LTE band after the width term; the file is optional"""
    try:
        with open(LTE_RSRP_OFFSETS) as f:
            return {k: float(v) for k, v in json.load(f).items() if not k.startswith("_")}
    except (OSError, ValueError, AttributeError):
        return {}


def calibrate_lte_rsrp(raw, band, nof_prb):
    """(rsrp, calibrated): the decoder's raw RSRP corrected for the channel width and the band;
    unchanged (False) when the band has no offset or the width is unknown"""
    off = lte_offsets_cache().get(str(band))
    n = FFT_SIZE.get(nof_prb)
    if off is None or n is None:
        return raw, False
    return round(raw - 20 * math.log10(n / 1024.0) + off, 1), True


_OFFSETS = None


def lte_offsets_cache():
    global _OFFSETS
    if _OFFSETS is None:
        _OFFSETS = lte_rsrp_offsets()
    return _OFFSETS


# MIB dl-Bandwidth -> channel bandwidth in MHz
MIB_BANDWIDTH = {"n6": 1.4, "n15": 3, "n25": 5, "n50": 10, "n75": 15, "n100": 20}


# every GSM carrier is 200 kHz wide
GSM_BANDWIDTH_MHZ = 0.2

# capture gains gsm_scan.py uses when none is given (bladeRF dB, HackRF "lna,vga")
GSM_GAINS = {"bladerf": {"GSM900": "15", "DCS1800": "30"}, "hackrf": {"GSM900": "24,16", "DCS1800": "32,20"}}


def gsm_rssi(level_dbfs, gain):
    """GSM RSSI in dBm: the BCCH carrier's power (sent in every timeslot, what a
    phone reports as RxLev), with srsue's conversion dBFS + 30 - (rx gain + 62).
    Not calibrated: compare GSM readings of one SDR with each other. Not with
    the LTE RSRP either, which srsRAN takes after an unnormalised FFT and comes
    out tens of dB higher (e.g. -35 dBm next to GSM carriers at -82 dBm)."""
    g = sum(float(x) for x in str(gain).split(","))  # HackRF: lna + vga
    return round(level_dbfs + 30 - (g + 62), 1)


def _backfill_gsm_rssi(conn):
    """GSM readings saved before the RSSI was: computed from their level and the
    scan's gain (given in its args, else gsm_scan.py's default for the SDR)"""
    rows = conn.execute("SELECT r.id, r.band, r.gsm, s.args FROM readings r LEFT JOIN scans s ON s.id = r.scan_id "
                        "WHERE r.rat = 'GSM' AND r.rsrp IS NULL AND r.gsm IS NOT NULL").fetchall()
    for rid, band, gsm, args in rows:
        try:
            level = json.loads(gsm)["level_dbfs"]
        except (ValueError, KeyError, TypeError):
            continue
        words = (args or "").split()
        sdr = words[words.index("--sdr") + 1] if "--sdr" in words[:-1] else "bladerf"
        flag = "--gain-low" if band == "GSM900" else "--gain-high"
        gain = words[words.index(flag) + 1] if flag in words[:-1] else GSM_GAINS.get(sdr, {}).get(band)
        if gain:
            conn.execute("UPDATE readings SET rsrp = ? WHERE id = ?", (gsm_rssi(level, gain), rid))


# TS 38.101-1 table 5.3.2-1 (FR1): transmission bandwidth configuration N_RB per SCS (kHz) and
# channel bandwidth (MHz); the carrierBandwidth of SIB1 is matched to it, else 12 * N_RB * SCS
NR_NRB = {15: {5: 25, 10: 52, 15: 79, 20: 106, 25: 133, 30: 160, 40: 216, 50: 270},
          30: {5: 11, 10: 24, 15: 38, 20: 51, 25: 65, 30: 78, 40: 106, 50: 133, 60: 162, 70: 189,
               80: 217, 90: 245, 100: 273},
          60: {10: 11, 15: 18, 20: 24, 25: 31, 30: 38, 40: 51, 50: 65, 60: 79, 70: 93, 80: 107,
               90: 121, 100: 135}}


def sib1_bandwidth_mhz(message):
    """channel bandwidth (MHz) of the cell from SIB1 (downlink scs-SpecificCarrierList: the widest
    carrier), or None"""
    try:
        m = message[0] if isinstance(message, list) else message
        sib1 = m["BCCH-DL-SCH-Message"]["message"]["c1"]["systemInformationBlockType1"]
        carriers = sib1["servingCellConfigCommon"]["downlinkConfigCommon"]["frequencyInfoDL"]["scs-SpecificCarrierList"]
        best = None
        for c in carriers:
            scs = int(str(c["subcarrierSpacing"]).replace("kHz", ""))
            n = int(c["carrierBandwidth"])
            bw = next((b for b, r in NR_NRB.get(scs, {}).items() if r == n), None)
            if bw is None:
                bw = round(n * 12 * scs / 1000.0, 1)
            best = bw if best is None else max(best, bw)
        return best
    except (KeyError, IndexError, TypeError, ValueError):
        return None


def _backfill_nr_bandwidth(conn):
    """NR readings saved before the bandwidth was read from the SIB1"""
    for rid, sib1 in conn.execute("SELECT id, sib1 FROM readings WHERE rat = 'NR' AND bandwidth_mhz IS NULL "
                                  "AND sib1 IS NOT NULL").fetchall():
        try:
            bw = sib1_bandwidth_mhz(json.loads(sib1))
        except ValueError:
            continue
        if bw is not None:
            conn.execute("UPDATE readings SET bandwidth_mhz = ? WHERE id = ?", (bw, rid))


def connect(path):
    conn = sqlite3.connect(path, timeout=10)
    conn.executescript(SCHEMA)
    for table, col, typ in MIGRATIONS:
        cols = [r[1] for r in conn.execute("PRAGMA table_info(%s)" % table)]
        if col not in cols:
            conn.execute("ALTER TABLE %s ADD COLUMN %s %s" % (table, col, typ))
    _backfill_gsm_rssi(conn)
    _backfill_nr_bandwidth(conn)
    conn.execute("UPDATE readings SET bandwidth_mhz = ? WHERE rat = 'GSM' AND bandwidth_mhz IS NULL",
                 (GSM_BANDWIDTH_MHZ,))
    conn.commit()
    return conn


def new_scan(conn, band=None, ppm=None, args=None):
    cur = conn.execute(
        "INSERT INTO scans (started, band, ppm, args) VALUES (?, ?, ?, ?)",
        (now(), band, ppm, args),
    )
    conn.commit()
    return cur.lastrowid


def end_scan(conn, scan_id):
    conn.execute("UPDATE scans SET finished = ? WHERE id = ?", (now(), scan_id))
    conn.commit()


def sib1_identity(sib1):
    """dict with mcc, mnc, plmns, tac, eci, enb_id, cell_id, cgi from a SIB1 JSON dict"""
    info = sib1["cellAccessRelatedInfo"]
    plmns = []
    for p in info["plmn-IdentityList"]:
        ident = p["plmn-Identity"]
        mcc = "".join(str(d) for d in ident.get("mcc", []))
        mnc = "".join(str(d) for d in ident["mnc"])
        plmns.append((mcc, mnc))
    # a PLMN without MCC inherits the previous one (TS 36.331)
    for i in range(1, len(plmns)):
        if not plmns[i][0]:
            plmns[i] = (plmns[i - 1][0], plmns[i][1])
    eci = int(info["cellIdentity"], 2)
    mcc, mnc = plmns[0]
    return {
        "mcc": mcc,
        "mnc": mnc,
        "plmns": " ".join("%s-%s" % p for p in plmns),
        "tac": int(info["trackingAreaCode"], 2),
        "eci": eci,
        "enb_id": eci >> 8,
        "cell_id": eci & 0xFF,
        "cgi": "%s-%s-%d" % (mcc, mnc, eci),
    }


def create_reading(conn, scan_id, earfcn, band=None, dl_freq_mhz=None, location=None,
                   detection="srsue"):
    t = now()
    loc = location or {}
    cur = conn.execute(
        """INSERT INTO readings (scan_id, time, updated, earfcn, band, dl_freq_mhz,
               lat, lon, accuracy_m, location_source, location_time, detection)
           VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)""",
        (scan_id, t, t, earfcn, band, dl_freq_mhz, loc.get("lat"), loc.get("lon"),
         loc.get("accuracy"), loc.get("source"), loc.get("time"), detection),
    )
    conn.commit()
    return cur.lastrowid


def update_reading(conn, reading_id, **fields):
    if not fields:
        return
    fields["updated"] = now()
    cols = ", ".join("%s = ?" % k for k in fields)
    conn.execute("UPDATE readings SET %s WHERE id = ?" % cols, (*fields.values(), reading_id))
    conn.commit()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("-d", "--database", default="/vol/output/readings.sqlite")
    sub = parser.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("new-scan")
    p.add_argument("--band", type=int)
    p.add_argument("--ppm", type=float)
    p.add_argument("--args")
    p = sub.add_parser("set-ppm")
    p.add_argument("scan_id", type=int)
    p.add_argument("ppm", type=float)
    p = sub.add_parser("end-scan")
    p.add_argument("scan_id", type=int)
    a = parser.parse_args()
    conn = connect(a.database)
    if a.cmd == "new-scan":
        print(new_scan(conn, a.band, a.ppm, a.args))
    elif a.cmd == "set-ppm":
        conn.execute("UPDATE scans SET ppm = ? WHERE id = ?", (a.ppm, a.scan_id))
        conn.commit()
    else:
        end_scan(conn, a.scan_id)
