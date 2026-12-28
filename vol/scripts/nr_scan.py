#!/usr/bin/env python3
"""5G NR scan, phase 1: SSB search + real MIB with the bladeRF.

For every NR-ARFCN of the list (the SSB position on the global raster) it records
a short capture and runs nr_ssb_scan on it (srsRAN SSB search: PCI, RSRP, SNR, CFO,
PBCH -> MIB). One reading per cell in the readings database (rat 'NR': NR-ARFCN in
earfcn, PCI in pci, RSRP in rsrp, MIB as JSON in mib; no CGI/PLMN/TAC yet, they
come with SIB1 in phase 2).

  nr_scan.py [-K list.txt] [--arfcns 641376,637632] [--gain G] [--secs 0.06] [--ppm P]
             [-R readings.sqlite] [-L location.json] [--keep DIR] [--dry-run]
  nr_scan.py --file capture.sc16 --arfcn 641376 --center 3625.68e6   (analyse a capture, no SDR)

Captures: 30.72 MSPS, int16 I/Q. All carriers that fit in ~20 MHz (30 kHz SCS) share one
capture. With a persistent lte_sib_decoder running (sib-scan.sh -P) the bladeRF is not
opened again (the decoder records, "rec" command); otherwise one bladeRF-cli session
records all the captures (opening the board costs ~2 s and in a VM makes it drop off the
USB bus, so never once per carrier).
"""
import argparse
import json
import os
import shutil
import signal
import subprocess
import tempfile
import sys
import time
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gsm_scan  # noqa: E402  (decoder_pid, DEC_PREFIX, tmp_dir)
import location  # noqa: E402
import readings_db  # noqa: E402

MAX_ROUNDS = 3  # the list, then the neighbours of those cells, then theirs
RATE = 30.72e6
ANALOG_BW = 28e6
# an SSB is 20 resource blocks wide; keep it (and its edges) inside the usable band
USABLE = 0.45 * RATE  # same limit as nr_ssb_scan
DC_GUARD = 2.0e6      # no SSB closer than this to the centre (DC spike of the SDR)
DEFAULT_LIST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "helpers", "earfcns", "nr_portugal.txt")
NR_SCAN = os.environ.get("NR_SSB_SCAN", "nr_ssb_scan")

# downlink ranges (MHz) of the FR1 bands seen in Portugal, first match wins
NR_BANDS = [("n28", 758, 803), ("n20", 791, 821), ("n8", 925, 960), ("n3", 1805, 1880), ("n1", 2110, 2170),
            ("n40", 2300, 2400), ("n38", 2570, 2620), ("n7", 2620, 2690), ("n41", 2496, 2690), ("n78", 3300, 3800),
            ("n77", 3300, 4200)]  # first match wins: n38 and n7 sit inside n41 and must come before it
TDD_BANDS = {"n38", "n40", "n41", "n77", "n78"}


def nr_arfcn_to_hz(n):
    """TS 38.104 5.4.2.1 global raster"""
    if n < 600000:
        return n * 5e3
    if n < 2016667:
        return 3000e6 + (n - 600000) * 15e3
    return 24250.08e6 + (n - 2016667) * 60e3


def band_of(freq_hz):
    mhz = freq_hz / 1e6
    for name, lo, hi in NR_BANDS:
        if lo <= mhz <= hi:
            return name
    return None


def default_gain(freq_hz):
    """bladeRF gains with the user's Cisco antennas (README): 15 below 1 GHz, 40 above; 3.5 GHz is
    outside those antennas' range, so a bit more (to be measured, see the README checklist)"""
    f = freq_hz / 1e6
    return 15 if f < 1000 else (40 if f < 3000 else 50)


def read_list(path):
    out = []
    for line in open(path):
        line = line.split("#")[0].strip()
        if line:
            out.append(int(line.split()[0]))
    return out


def find_centre(freqs):
    """an RF centre (multiple of 30 kHz) that has every SSB inside the usable band and none of them
    within DC_GUARD of it, or None"""
    half = 3.6e6 if max(freqs) >= 3e9 else 1.8e6
    mid, step = (min(freqs) + max(freqs)) / 2, 30e3
    for d in (0, 3e6, -3e6, 5.04e6, -5.04e6, 7e6, -7e6, 9e6, -9e6):
        c = round((mid + d) / step) * step
        # put the lowest SSB exactly on the subcarrier grid (the SDR tunes to 1 Hz); the others of the
        # group are rotated digitally by nr_ssb_scan when the raster does not fall on the grid
        scs = 30e3 if max(freqs) >= 3e9 else 15e3
        c = min(freqs) - round((min(freqs) - c) / scs) * scs
        if all(abs(f - c) + half <= USABLE and abs(f - c) >= DC_GUARD for f in freqs):
            return c
    return None


def plan_captures(arfcns):
    """group the SSBs into captures: [(centre_hz, default_gain, [arfcn, ...])]. A capture serves
    every SSB within the usable band (SSB 7.2 MHz wide at 30 kHz SCS, 3.6 MHz at 15 kHz) as long as
    the SDR's DC spike can be kept away from all of them; the centre is on a 30 kHz multiple so that
    the SSB offsets stay multiples of the subcarrier spacing."""
    items = sorted((nr_arfcn_to_hz(n), n) for n in set(arfcns))
    plan, i = [], 0
    while i < len(items):
        j, centre = i + 1, find_centre([items[i][0]])
        while j < len(items):
            c = find_centre([f for f, _ in items[i:j + 1]])
            if c is None:
                break
            j, centre = j + 1, c
        group = items[i:j]
        plan.append((centre, default_gain(sum(f for f, _ in group) / len(group)), [n for _, n in group]))
        i = j
    return plan


# SIB1 mode: CORESET0 is up to 17.3 MHz wide and sits around the SSB (4.4-6.9 MHz below its lower edge at most), so
# every SSB gets its own capture, centred 2.52 MHz (84 subcarriers of 30 kHz) below the SSB: CORESET0 then lies
# inside the +-13.8 MHz that are usable at 30.72 MSPS and the SDR's DC spike stays out of the PSS/SSS
SIB1_SHIFT = 2.52e6


def plan_sib1(arfcns):
    """one capture per SSB: [(centre_hz, default_gain, [arfcn])]"""
    out = []
    for n in sorted(set(arfcns)):
        f = nr_arfcn_to_hz(n)
        out.append((round((f - SIB1_SHIFT) / 30e3) * 30e3, default_gain(f), [n]))
    return out


def sib4_carriers(res):
    """NR-ARFCNs of the inter-frequency neighbours advertised in the cell's SIB4 (dl-CarrierFreq of
    interFreqCarrierFreqList: the SSB frequency of that carrier)"""
    found = set()

    def walk(x):
        if isinstance(x, dict):
            for k, v in x.items():
                if k == "dl-CarrierFreq" and isinstance(v, int):
                    found.add(v)
                else:
                    walk(v)
        elif isinstance(x, list):
            for v in x:
                walk(v)
    for msg in res.get("si", []):
        for item in msg.get("items", []):
            if "sib4" in item:
                walk(item["sib4"])
    return found


def plausible_ssb(n):
    """worth a capture: inside a band we know, and on the synchronisation raster (n78/n77: 3000 MHz +
    N * 1.44 MHz = every 96th NR-ARFCN from 600000)"""
    f = nr_arfcn_to_hz(n)
    if band_of(f) is None:
        return False
    return f < 3e9 or (n - 600000) % 96 == 0


def decoder_rate_ok():
    return gsm_scan.decoder_rate() == RATE  # the daemon's fixed rate: the "-r" of its .cfg


class BladeRFCli:
    """one bladeRF-cli session records every capture"""

    def __init__(self, plan, files, n, ppm, gain):
        self.plan, self.files, self.n, self.ppm, self.gain = plan, files, n, ppm, gain
        self.proc = None
        self.bytes = n * 4

    def start(self):
        cmds = ["set samplerate rx %d" % RATE, "set bandwidth rx %d" % ANALOG_BW, "set agc rx off"]
        for (centre, g, _), f in zip(self.plan, self.files):
            tuned = int(round(centre * (1 + self.ppm / 1e6)))
            cmds += ["set frequency rx %d" % tuned, "set gain rx %s" % (self.gain if self.gain is not None else g),
                     "rx config file=%s format=bin n=%d" % (f, self.n), "rx start", "rx wait"]
        # keep what bladeRF-cli says ("No bladeRF device(s) available" ...) to show it when a capture fails
        self.log = tempfile.TemporaryFile()
        self.proc = subprocess.Popen(["bladeRF-cli", "-e", "; ".join(cmds)], stdout=self.log, stderr=subprocess.STDOUT)

    def wait(self, i):
        deadline = time.monotonic() + 20 + 2 * (self.n / RATE + 0.5) * (i + 1)
        while time.monotonic() < deadline:
            try:
                if os.path.getsize(self.files[i]) == self.bytes:
                    return True
            except OSError:
                pass
            if self.proc.poll() is not None:
                try:
                    return os.path.getsize(self.files[i]) == self.bytes
                except OSError:
                    self.log.seek(0)
                    msg = self.log.read().decode(errors="replace").strip().splitlines()
                    print("[nr] bladeRF-cli: %s" % (" | ".join(msg[-3:]) or "exited without output"), flush=True)
                    return False
            time.sleep(0.02)
        return False

    def stop(self):
        if self.proc and self.proc.poll() is None:
            self.proc.send_signal(signal.SIGINT)  # SIGINT lets bladeRF-cli close the board; -9 makes QEMU drop it
            try:
                self.proc.wait(8)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()


class DaemonRec:
    """the captures recorded by the open lte_sib_decoder ("rec file hz secs gain" over its FIFOs)"""

    def __init__(self, plan, files, n, ppm, gain):
        self.plan, self.files, self.secs, self.ppm, self.gain = plan, files, n / RATE, ppm, gain
        self.ok = [False] * len(plan)

    def start(self):
        pass

    def _line(self, fd, timeout):
        import select
        buf, end = b"", time.monotonic() + timeout
        while not buf.endswith(b"\n"):
            left = end - time.monotonic()
            if left <= 0 or not select.select([fd], [], [], left)[0]:
                return None
            ch = os.read(fd, 1)
            if not ch:
                return None
            buf += ch
        return buf.decode(errors="replace").strip()

    def wait(self, i):
        if i == 0:
            self._record_all()
        return self.ok[i]

    def _record_all(self):
        fin = os.open(gsm_scan.DEC_PREFIX + ".in", os.O_RDWR)
        fout = os.open(gsm_scan.DEC_PREFIX + ".out", os.O_RDWR)
        try:
            os.write(fin, b"hello\n")
            while True:  # discard what a previous client left, up to our hello
                line = self._line(fout, 120)
                if line is None or line == "hello":
                    break
            for i, ((centre, g, _), f) in enumerate(zip(self.plan, self.files)):
                tuned = int(round(centre * (1 + self.ppm / 1e6)))
                os.write(fin, ("rec %s %d %.3f %s\n" % (f, tuned, self.secs, self.gain if self.gain is not None else g)).encode())
                while True:
                    line = self._line(fout, 60)
                    if line is None or line == "rec failed":
                        return
                    if line.startswith("recorded"):
                        break
                    if line and not line.startswith("captured"):
                        print("[nr] decoder: " + line[:160], flush=True)
                self.ok[i] = True
        finally:
            os.close(fin)
            os.close(fout)

    def stop(self):
        pass


def analyse(path, centre, arfcn, gain, skip, srate=RATE, fmt="sc16", sib1=False, si=False, multi=False, offset_db=0.0):
    """run nr_ssb_scan on a capture for one SSB; the JSON line it prints, or None"""
    cmd = [NR_SCAN, "-i", path, "-x", fmt, "-r", "%d" % srate, "-f", "%d" % centre, "-a", str(arfcn), "-k", str(skip)]
    if si:
        cmd.append("-2")
    elif sib1:
        cmd.append("-1")
    if multi:
        cmd.append("-m")
    if band_of(nr_arfcn_to_hz(arfcn)) in TDD_BANDS:
        cmd += ["-d", "tdd"]  # nr_ssb_scan assumes tdd only above 3 GHz; n38/n40/n41 are TDD below it
    if gain is not None:
        cmd += ["-g", str(gain), "-O", "%g" % (62.0 - offset_db)]  # rsrp_dbm = dBFS + 30 - gain - (62 - offset)
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode == 1:
        print("[nr] %s" % (r.stderr.strip() or r.stdout.strip()), flush=True)
        return None
    try:
        return json.loads(r.stdout)
    except ValueError:
        return None


RSRP_OFFSETS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "helpers", "rsrp_offsets_nr.json")


def rsrp_offsets():
    """per-band dB added to the NR RSRP, from helpers/rsrp_offsets_nr.json ({"n78": -3.5}); the file is
    optional (no offsets = the uncalibrated convention shared with the LTE decoder)"""
    try:
        with open(RSRP_OFFSETS) as f:
            return {k: float(v) for k, v in json.load(f).items() if not k.startswith("_")}
    except (OSError, ValueError, AttributeError):
        return {}


def save(conn, scan_id, res, loc):
    arfcn = res["nr_arfcn"]
    freq = nr_arfcn_to_hz(arfcn)
    rid = readings_db.create_reading(conn, scan_id, arfcn, band_of(freq), round(freq / 1e6, 2), loc, detection="decoder")
    fields = {"rat": "NR", "pci": res["pci"], "mib": json.dumps(res["mib"])}
    if "rsrp_dbm" in res:
        fields["rsrp"] = res["rsrp_dbm"]
        if band_of(freq) in rsrp_offsets():  # offset applied by analyse() (README 78)
            fields["rsrp_cal"] = 1
    s1 = res.get("sib1")
    if s1 and s1.get("ok"):
        # NR: eci = NCI (36 bit), enb_id = gNB (NCI >> 12), cell_id = NCI & 0xfff, sib1 = the SIB1 as JSON
        fields.update(mcc=s1["mcc"], mnc=s1["mnc"], plmns="%s-%s" % (s1["mcc"], s1["mnc"]), tac=s1["tac"],  # tac None: not in this SIB1
                      eci=s1["nci"], enb_id=s1["gnb"], cell_id=s1["nci"] & 0xfff,
                      cgi="%s-%s-%d" % (s1["mcc"], s1["mnc"], s1["nci"]), sib1=json.dumps(s1["message"]),
                      bandwidth_mhz=readings_db.sib1_bandwidth_mhz(s1["message"]))
    # SIB2-5 (and others) from the SI messages: sibN = the SIB as JSON, first copy of each
    for msg in res.get("si", []):
        for item in msg.get("items", []):
            for name, body in item.items():
                if name in readings_db.SIBS and name not in fields:
                    fields[name] = json.dumps(body)
    readings_db.update_reading(conn, rid, **fields)
    return rid


def si_got(res):
    """the SIBs (sib2, sib3...) whose SI messages were decoded"""
    return {k for m in res.get("si", []) for it in m.get("items", []) for k in it}


def si_missing(res):
    """(announced SIBs not decoded, the longest SI period among the messages carrying them, in frames)"""
    got = si_got(res)
    miss, per = set(), 0
    for sc in res.get("si_sched", []):
        lost = {b for b in sc["sibs"] if b not in got}
        if sc["broadcasting"] and lost:
            miss |= lost
            per = max(per, sc["periodicity_frames"])
    return miss, per


def fill_si(conn, rid, res):
    """add the SIBs that a longer capture decoded to a saved reading (never overwrites a SIB it has);
    returns the names added"""
    row = conn.execute("SELECT %s FROM readings WHERE id = ?" % ", ".join(readings_db.SIBS), (rid,)).fetchone()
    have = {k for k, v in zip(readings_db.SIBS, row) if v}
    fields = {}
    for msg in res.get("si", []):
        for item in msg.get("items", []):
            for name, body in item.items():
                if name in readings_db.SIBS and name not in have and name not in fields:
                    fields[name] = json.dumps(body)
    readings_db.update_reading(conn, rid, **fields)
    return sorted(fields)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("-K", "--list", default=DEFAULT_LIST, help="NR-ARFCN list (default helpers/earfcns/nr_portugal.txt)")
    p.add_argument("--arfcns", help="comma separated NR-ARFCN of the SSBs (instead of the list)")
    p.add_argument("--gain", type=float, help="bladeRF gain (default: 15 below 1 GHz, 40 up to 3 GHz, 50 above)")
    p.add_argument("--secs", type=float, help="capture length (default 0.06 s; 0.34 s with --sib1: some cells send SIB1 only every 160 ms, "
                                              "and the decoder needs one full period plus margin)")
    p.add_argument("--ppm", type=float, default=0.0, help="SDR clock error (positive tunes higher)")
    p.add_argument("-R", "--readings-db", default="/vol/output/readings.sqlite")
    p.add_argument("-L", "--location-file", default=location.LOCATION_FILE)
    p.add_argument("--keep", help="directory where the captures are kept (offline experiments); they hold no "
                                  "identifying data but are large (~7 MB)")
    p.add_argument("--sib1", action="store_true", help="also decode SIB1 (PLMN, TAC, NCI): one 0.4 s capture per SSB")
    p.add_argument("--si", action="store_true", help="SIB1 plus the SI messages (SIB2, 3, 4, 5...): needs a capture that spans "
                                                     "their periods (--si-secs)")
    p.add_argument("--si-secs", type=float, default=1.3, help="capture length with --si (default 1.3 s: SI periods up to 128 frames; "
                                                              "rf256 and longer need more, and memory: ~0.25 GB per second)")
    p.add_argument("--long-secs", type=float, default=5.6, help="longest capture of the extra pass for a cell whose SI messages "
                                                                "have periods longer than --si-secs (default 5.6 s: rf512 = 5.12 s)")
    p.add_argument("--long-min", type=float, default=0.0, help="shortest long recapture in seconds (default 0; e.g. 5 "
                                                               "to test the ~5 s capture with --si-secs 0.4 on a cell that "
                                                               "misses SIBs)")
    p.add_argument("--no-long", action="store_true", help="no extra long capture for SIBs that did not fit in --si-secs")
    p.add_argument("--no-neighbours", action="store_true", help="do not check the carriers that the SIB4 of the decoded "
                                                                "cells advertise (default: further rounds check them)")
    p.add_argument("--single", action="store_true", help="only the strongest cell of each carrier (default: also look for a "
                                                         "second one with another PCI mod 3, nr_ssb_scan -m)")
    p.add_argument("--dry-run", action="store_true", help="print the capture plan and exit")
    p.add_argument("--file", help="analyse this capture (int16 I/Q, 30.72 MSPS) instead of recording")
    p.add_argument("--arfcn", type=int, help="with --file: the SSB NR-ARFCN")
    p.add_argument("--center", type=float, help="with --file: RF centre frequency of the capture (Hz)")
    a = p.parse_args()
    a.sib1 = a.sib1 or a.si
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))   # web app Stop: run the finally blocks (captures removed)

    if a.file:
        if not a.arfcn or not a.center:
            p.error("--file needs --arfcn and --center")
        res = analyse(a.file, a.center, a.arfcn, a.gain, 0, sib1=a.sib1, si=a.si, multi=not a.single and a.sib1)
        print(json.dumps(res))
        return 0 if res and res.get("found") else 2

    offsets = rsrp_offsets()
    arfcns = [int(x) for x in a.arfcns.split(",")] if a.arfcns else read_list(a.list)
    plan = plan_sib1(arfcns) if a.sib1 else plan_captures(arfcns)
    if a.secs is None:
        a.secs = a.si_secs if a.si else 0.34 if a.sib1 else 0.06
    for centre, g, ns in plan:
        print("[nr] capture at %.2f MHz, gain %s: %s" % (centre / 1e6, a.gain if a.gain is not None else g, " ".join(
            "%d (%.2f MHz %s)" % (n, nr_arfcn_to_hz(n) / 1e6, band_of(nr_arfcn_to_hz(n))) for n in ns)), flush=True)
    if a.dry_run:
        return 0

    skip = int(0.05 * RATE)                # the first 50 ms after a retune are not clean
    n = skip + int(a.secs * RATE)
    use_dec = gsm_scan.decoder_pid() and decoder_rate_ok()
    if gsm_scan.decoder_pid() and not use_dec:
        print("[nr] the persistent lte_sib_decoder does not run at 30.72 MSPS: stop it (sib-scan without -P) or "
              "start it with -r 30.72e6", flush=True)
        return 1
    conn = readings_db.connect(a.readings_db)
    scan_id = readings_db.new_scan(conn, None, a.ppm or None, "nr_scan --arfcns %s" % ",".join(map(str, arfcns)))
    print("scan id: %d" % scan_id, flush=True)
    t0, cells, failed, planned = time.monotonic(), 0, 0, 0
    checked = set(arfcns)
    for rnd in range(MAX_ROUNDS):
        neigh = set()
        redo = []   # (capture centre, gain, arfcn, [(reading id, PCI, SSB index)], seconds) for the long pass
        planned += len(plan)
        d = gsm_scan.tmp_dir(len(plan) * n * 4 + 50e6)
        files = [os.path.join(d, "nr_%d_%d.sc16" % (os.getpid(), i)) for i in range(len(plan))]
        for f in files:
            try:
                os.unlink(f)
            except OSError:
                pass
        rec = (DaemonRec if use_dec else BladeRFCli)(plan, files, n, a.ppm, a.gain)
        if use_dec:
            print("[nr] using the open lte_sib_decoder (no new open of the bladeRF)", flush=True)

        # analyses run in parallel, one nr_ssb_scan per SSB (decision 93). With the decoder every
        # capture is recorded before the first one is ready, so nothing competes with the radio; a
        # bladeRF-cli session is still recording meanwhile: one analysis at a time there
        pool = ThreadPoolExecutor((os.cpu_count() or 1) if use_dec else 1)
        try:
            rec.start()
            jobs = {}   # capture index -> [(arfcn, future)]
            for i, (centre, g, ns) in enumerate(plan):
                if not rec.wait(i):
                    continue
                jobs[i] = [(arfcn, pool.submit(analyse, files[i], centre, arfcn, a.gain if a.gain is not None else g, skip,
                                               sib1=a.sib1, si=a.si, multi=not a.single and a.sib1,
                                               offset_db=offsets.get(band_of(nr_arfcn_to_hz(arfcn)), 0.0)))
                           for arfcn in ns]
            for i, (centre, g, ns) in enumerate(plan):
                if i not in jobs:
                    print("[nr] capture at %.2f MHz failed" % (centre / 1e6), flush=True)
                    failed += 1
                    continue
                gain = a.gain if a.gain is not None else g
                loc = location.current(a.location_file)
                for arfcn, job in jobs[i]:
                    top = job.result()
                    saved = []
                    longest = 0
                    for k, res in enumerate([top] + ((top or {}).get("others") or [])):
                        if res and res.get("found"):
                            saved.append((save(conn, scan_id, res, loc), res["pci"], res["ssb_idx"]))
                            if a.si and res.get("sib1", {}).get("ok"):
                                longest = max(longest, si_missing(res)[1])
                            neigh |= sib4_carriers(res)
                            cells += 1
                            m = res["mib"]
                            print("[nr] NR-ARFCN %d (%s %.2f MHz): PCI %d, SSB %d, RSRP %s dBm, SNR %.1f dB, CFO %d Hz, "
                                  "SFN %d, CORESET0 %d, SS0 %d%s%s" % (
                                      arfcn, band_of(nr_arfcn_to_hz(arfcn)), nr_arfcn_to_hz(arfcn) / 1e6, res["pci"],
                                      res["ssb_idx"], res.get("rsrp_dbm", "?"), res["snr_db"], res["cfo_hz"],
                                      m["systemFrameNumber"], m["controlResourceSetZero"], m["searchSpaceZero"],
                                      " (BARRED)" if m["cellBarred"] else "", "  [additional cell %d on this carrier]" % k if k else ""), flush=True)
                            s1 = res.get("sib1")
                            if s1 and s1.get("ok"):
                                print("[nr]   SIB1: PLMN %s-%s, TAC %s, NCI %d (gNB %d, cell %d)  [%s]" % (
                                    s1["mcc"], s1["mnc"], s1["tac"] if s1["tac"] is not None else "-", s1["nci"], s1["gnb"], s1["nci"] & 0xfff,
                                    s1["geometry"]), flush=True)
                            elif s1:
                                print("[nr]   SIB1: not decoded (%s)" % s1.get("why"), flush=True)
                            if a.si and s1 and s1.get("ok"):
                                got = sorted({k for m in res.get("si", []) for it in m.get("items", []) for k in it})
                                want = sorted({b for sc in res.get("si_sched", []) if sc["broadcasting"] for b in sc["sibs"]})
                                per = ", ".join("%s every %d fr" % ("+".join(sc["sibs"]), sc["periodicity_frames"])
                                                for sc in res.get("si_sched", []) if sc["broadcasting"])
                                print("[nr]   SI: got %s; announced %s (%s)%s" % (
                                    " ".join(got) or "none", " ".join(want) or "none", per or "-",
                                    "" if res.get("si_search_space", 0) == 0 else
                                    " [SI search space %d: %s]" % (res["si_search_space"], "its own occasions" if res.get("si_ss") else "not usable, SS0 tried")), flush=True)
                        else:
                            print("[nr] NR-ARFCN %d (%.2f MHz): no cell" % (arfcn, nr_arfcn_to_hz(arfcn) / 1e6), flush=True)
                    # an announced SIB not decoded: a longer capture later
                    # (one SI window per period, so the capture must span a whole period plus margin)
                    if a.si and not a.no_long and longest:
                        redo.append((centre, gain, arfcn, saved,
                                     min(max(longest * 0.01 + 0.3, 2 * a.secs, a.long_min), a.long_secs)))
                if a.keep:
                    os.makedirs(a.keep, exist_ok=True)
                    shutil.copy(files[i], os.path.join(a.keep, "nr.%s.%d.%.3fMHz.30.72MSPS.sc16" % (
                        time.strftime("%H%M%S"), i, centre / 1e6)))
                os.unlink(files[i])
        finally:
            pool.shutdown(cancel_futures=True)
            rec.stop()
            for f in files:
                try:
                    os.unlink(f)
                except OSError:
                    pass
        for centre, gain, arfcn, saved, secs in redo:
            print("[nr] NR-ARFCN %d: SIBs with a period longer than %.1f s missing, recording %.1f s" % (
                arfcn, a.secs, secs), flush=True)
            nl = skip + int(secs * RATE)
            f = os.path.join(gsm_scan.tmp_dir(nl * 4 + 50e6), "nr_long_%d.sc16" % os.getpid())
            lrec = (DaemonRec if use_dec else BladeRFCli)([(centre, gain, [arfcn])], [f], nl, a.ppm, a.gain)
            try:
                lrec.start()
                if not lrec.wait(0):
                    print("[nr] long capture failed", flush=True)
                    continue
                res = analyse(f, centre, arfcn, gain, skip, sib1=True, si=True, multi=not a.single,
                              offset_db=offsets.get(band_of(nr_arfcn_to_hz(arfcn)), 0.0))
            finally:
                lrec.stop()
                try:
                    os.unlink(f)
                except OSError:
                    pass
            todo = dict((pci, rid) for rid, pci, ssb in saved)   # the SSB index may change between captures
            for r in [res] + ((res or {}).get("others") or []):
                if r and r.get("found") and r.get("sib1", {}).get("ok") and r["pci"] in todo:
                    added = fill_si(conn, todo.pop(r["pci"]), r)
                    print("[nr]   PCI %d: long capture added %s%s" % (r["pci"], " ".join(added) or "nothing", "" if not si_missing(r)[0] else
                                                                       " (still missing %s)" % " ".join(sorted(si_missing(r)[0]))), flush=True)
            for pci in todo:
                print("[nr]   PCI %d: not decoded with SIB1 in the long capture, nothing added" % pci, flush=True)
        extra = sorted(n for n in neigh if n not in checked and plausible_ssb(n))
        if not extra or a.no_neighbours or not a.sib1:
            break
        print("[nr] SIB4 neighbours to check: %s" % " ".join("%d (%s)" % (n, band_of(nr_arfcn_to_hz(n))) for n in extra), flush=True)
        checked |= set(extra)
        plan = plan_sib1(extra)
    readings_db.end_scan(conn, scan_id)
    print("[nr] %d cells in %.0f s" % (cells, time.monotonic() - t0), flush=True)
    if failed and failed == planned:
        print("[nr] every capture failed: is the bladeRF connected?", flush=True)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
