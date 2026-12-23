#!/usr/bin/env python3
# Build a readings database with FICTITIOUS data, for web app screenshots and demos.
# Cells use the 3GPP test network PLMN 001-01; PCIs, TACs and cell IDs are made up;
# positions follow a made-up drive along the Lisbon riverfront (public roads) and an earlier walk
# around a public square. Signal levels are invented (a smooth variation plus noise).
#
#   python3 make_demo_db.py /vol/output/demo.sqlite /vol/output/demo_tracks.json
#   python3 /vol/webapp/server.py --port 8081 --db /vol/output/demo.sqlite \
#       --learned /vol/output/demo_learned.json --tracks /vol/output/demo_tracks.json
import json
import math
import os
import random
import sys
from datetime import datetime, timedelta, timezone

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts"))
import readings_db  # noqa: E402

path = sys.argv[1] if len(sys.argv) > 1 else "demo.sqlite"
meta_path = sys.argv[2] if len(sys.argv) > 2 else None
if os.path.exists(path):
    os.unlink(path)
random.seed(7)

# (earfcn, band, DL MHz, bandwidth MHz, decoded?, cell reselection priority)
CARRIERS = [(6200, "20", 796.0, 10, True, 7), (6300, "20", 806.0, 10, True, 7), (6400, "20", 816.0, 10, True, 7),
            (3475, "8", 927.5, 5, True, 5), (1700, "3", 1855.0, 20, False, 6), (1875, "3", 1872.5, 10, True, 6),
            (500, "1", 2160.0, 20, False, 4), (2800, "7", 2625.0, 10, True, 3)]
NR = [(641376, "n78", 3620.64, 3), (154570, "n28", 772.85, 6)]
GSM = [(30, "900", 947.0), (62, "900", 952.8), (700, "1800", 1842.0)]
# a drive along the riverfront: Alcântara, Cais do Sodré, Praça do Comércio, Santa Apolónia
ROUTE = [(38.70330, -9.17730), (38.70450, -9.16700), (38.70560, -9.15400), (38.70600, -9.14470),
         (38.70690, -9.14000), (38.70750, -9.13660), (38.70900, -9.13250), (38.71050, -9.12650),
         (38.71400, -9.12220)]
WALK = [(38.70755, -9.13660), (38.70815, -9.13590), (38.70870, -9.13700), (38.70800, -9.13780),
        (38.70720, -9.13720)]
MIB_BW = {1.4: "n6", 3: "n15", 5: "n25", 10: "n50", 15: "n75", 20: "n100"}
NOTE = "fictitious demo data"


def along(route, f):
    """position at fraction f (0..1) of the polyline, by distance"""
    seg = [math.hypot(b[0] - a[0], (b[1] - a[1]) * 0.78) for a, b in zip(route, route[1:])]
    d = f * sum(seg)
    for (a, b), l in zip(zip(route, route[1:]), seg):
        if d <= l or (a, b) == (route[-2], route[-1]):
            u = min(d / l, 1.0)
            return a[0] + (b[0] - a[0]) * u, a[1] + (b[1] - a[1]) * u
        d -= l


conn = readings_db.connect(path)


def new_scan(start, minutes, label):
    scan = readings_db.new_scan(conn, None, 20.4, label)
    conn.execute("UPDATE scans SET started = ?, finished = ? WHERE id = ?",
                 (start.isoformat(timespec="seconds"),
                  (start + timedelta(minutes=minutes)).isoformat(timespec="seconds"), scan))
    return scan


def level(k, x, base):
    """a smooth variation along the route (x in 0..1) plus noise, different per carrier"""
    return round(base + 11 * math.sin(2 * math.pi * (2.2 * x + 0.37 * k)) + random.uniform(-3, 3), 1)


def where(route, x):
    lat, lon = along(route, min(max(x, 0), 1))
    return lat + random.uniform(-3e-5, 3e-5), lon + random.uniform(-3e-5, 3e-5)


def loc_at(route, x, t):
    lat, lon = where(route, x)
    return {"lat": lat, "lon": lon, "accuracy": 5.0, "source": "gpsd", "time": t}


def lte(scan, k, car, x, t, loc, seg, rng):
    e, band, freq, bw, decoded, prio = car
    rid = readings_db.create_reading(conn, scan, e, band, freq, loc, detection="srsue" if decoded else "pss")
    fields = {"pci": 3 * (40 + 7 * k) + seg % 3, "bandwidth_mhz": bw, "time": t, "updated": t}
    if decoded:
        eci = (1000 + 11 * k) << 8 | (10 + seg)
        sched = [{"si-Periodicity": "rf16", "sib-MappingInfo": ["sibType3"]},
                 {"si-Periodicity": "rf32", "sib-MappingInfo": ["sibType5"]}]
        sib1 = {"cellAccessRelatedInfo": {
            "plmn-IdentityList": [{"plmn-Identity": {"mcc": [0, 0, 1], "mnc": [0, 1]},
                                   "cellReservedForOperatorUse": "notReserved"}],
            "trackingAreaCode": format(100 + k, "016b"), "cellIdentity": format(eci, "028b"),
            "cellBarred": "notBarred"}, "schedulingInfoList": sched, "note": NOTE}
        fields.update(readings_db.sib1_identity(sib1))
        fields.update({
            "rsrp": level(k, x, -88), "mib": json.dumps({"dl-Bandwidth": MIB_BW[bw], "note": NOTE}),
            "sib1": json.dumps(sib1), "sib2": json.dumps({"note": NOTE}),
            "sib3": json.dumps({"cellReselectionInfoCommon": {"q-Hyst": "dB4"},
                                "cellReselectionServingFreqInfo": {"cellReselectionPriority": prio}, "note": NOTE}),
        })
        if random.random() > 0.15:  # now and then SIB5 is missing: the "missing SIB" badge
            fields["sib5"] = json.dumps({"interFreqCarrierFreqList": [{"dl-CarrierFreq": c[0]} for c in CARRIERS
                                                                      if c[0] != e][:4], "note": NOTE})
    readings_db.update_reading(conn, rid, **fields)
    conn.execute("UPDATE readings SET updated = ? WHERE id = ?", (t, rid))


def nr(scan, k, car, x, t, loc, seg):
    arfcn, band, freq, prio = car
    rid = readings_db.create_reading(conn, scan, arfcn, band, freq, loc, detection="decoder")
    nci = (900000 + 17 * k + seg) << 12 | (3 + k)
    readings_db.update_reading(
        conn, rid, rat="NR", pci=300 + 11 * k + seg, rsrp=level(k + 3, x, -92), time=t, updated=t,
        mcc="001", mnc="01", plmns="001-01", tac=200 + k, eci=nci, enb_id=nci >> 12, cell_id=nci & 0xFFF,
        cgi="001-01-%d" % nci, bandwidth_mhz=100 if band == "n78" else 20,
        mib=json.dumps({"systemFrameNumber": 100, "note": NOTE}),
        sib1=json.dumps({"servingCellConfigCommon": {"note": NOTE}}),
        sib2=json.dumps({"cellReselectionServingFreqInfo": {"cellReselectionPriority": prio}, "note": NOTE}))


def gsm(scan, k, car, x, t, loc, seg):
    arfcn, band, freq = car
    rid = readings_db.create_reading(conn, scan, arfcn, band, freq, loc, detection="gsm")
    ci = 20000 + 37 * k + seg
    readings_db.update_reading(
        conn, rid, rat="GSM", pci=10 + k * 9 + seg, rsrp=level(k + 5, x, -78), time=t, updated=t,
        mcc="001", mnc="01", plmns="001-01", tac=4000 + k, cell_id=ci, cgi="001-01-%d-%d" % (4000 + k, ci),
        gsm=json.dumps({"bsic": 10 + k * 9 + seg, "level_dbfs": -40.0, "si": ["SI1", "SI2", "SI3", "SI4"], "note": NOTE}))


# times are relative to now, so the demo drive has just ended (the driving-mode panel shows it) and
# the period buttons (1 h, 1 d) have something to show
now = datetime.now(timezone.utc).replace(second=0, microsecond=0)
# earlier walk around a public square (3 scans): the second track, yesterday
w0 = now - timedelta(days=1, hours=1)
for n in range(3):
    start = w0 + timedelta(minutes=7 * n)
    scan = new_scan(start, 5, "-K (demo)")
    for k, car in enumerate(CARRIERS):
        if random.random() < 0.25:
            continue
        x = (n + k / len(CARRIERS)) / 3
        t = (start + timedelta(seconds=30 + 30 * k)).isoformat(timespec="seconds")
        lte(scan, k, car, x, t, loc_at(WALK, x, t), n, WALK)
walk_first = w0.isoformat(timespec="seconds")

# the drive: 4 scans of 5 min, 1 min apart (one track), ~20 min along ~5.5 km
d0 = now - timedelta(minutes=26)
SPAN = 4 * 6 * 60.0
for n in range(4):
    start = d0 + timedelta(minutes=6 * n)
    scan = new_scan(start, 5, "-K (demo)")
    for k, car in enumerate(CARRIERS):
        if random.random() < 0.2:
            continue
        dt = 25 + 28 * k
        x = (n * 360 + dt) / SPAN
        t = (start + timedelta(seconds=dt)).isoformat(timespec="seconds")
        lte(scan, k, car, x, t, loc_at(ROUTE, x, t), int(x * 4), ROUTE)
    for k, car in enumerate(NR):
        if random.random() < 0.15:
            continue
        dt = 250 + 8 * k
        x = (n * 360 + dt) / SPAN
        t = (start + timedelta(seconds=dt)).isoformat(timespec="seconds")
        nr(scan, k, car, x, t, loc_at(ROUTE, x, t), int(x * 4))
    for k, car in enumerate(GSM):
        if random.random() < 0.2:
            continue
        dt = 270 + 8 * k
        x = (n * 360 + dt) / SPAN
        t = (start + timedelta(seconds=dt)).isoformat(timespec="seconds")
        gsm(scan, k, car, x, t, loc_at(ROUTE, x, t), int(x * 4))
conn.commit()
print("demo database:", path)

if meta_path:  # a favourite with a description, for the Tracks view
    with open(meta_path, "w") as f:
        json.dump({d0.isoformat(timespec="seconds"): {"description": "Riverfront drive (demo)", "favorite": True},
                   walk_first: {"description": "Walk around the square (demo)"}}, f, indent=1)
    print("demo tracks file:", meta_path)
