# Scanning LTE with `sib-scan.sh`

The command-line scanner (also what the [web app](webapp.md) runs). 4G with srsue, or with `lte_sib_decoder` when the SDR is a bladeRF.

## How it works

`vol/sib-scan.sh` drives the scan:

1. **Find a cell**
   - default: `cell_search` walks the band EARFCN by EARFCN until it finds a cell;
   - `-K "e1 e2 …"` (HackRF): a list of known EARFCNs is checked for cells with
     PSS/SSS, and EARFCNs advertised in SIB5 are added (see [Known EARFCNs](webapp.md#known-earfcns));
   - `-S` (HackRF): `hackrf_sweep` measures the whole band, LTE carriers are
     found in the spectrum and their exact EARFCN is confirmed with PSS/SSS;
   - `-q "e1 e2 …"`: an explicit list of EARFCNs.
2. **Decode**: srsue is started on the EARFCN and `parse_save_sib.py` reads
   its log, saving MIB, RSRP and SIBs to SQLite (see [Timeouts](#timeouts)):
   one row per EARFCN in `cells.sqlite`, and one row per reading, with
   location, CGI and PCI, in `readings.sqlite` (see [Readings database](database.md#readings-database)).
3. **Follow neighbours**: EARFCNs listed in SIB5 are scanned the same way,
   recursively (disable with `-n`).
4. With `cell_search`, the band search resumes where it stopped until the
   end of the range.

## sib-scan.sh options

```
usage: sib-scan.sh [OPTION]...
  -h      show this help message
  -d      device name (UHD,soapy,bladeRF)
  -a      device args (example: "rxant=LNAW")
  -g      rx gain (default: 30)
  -G      rx gain for EARFCNs at 1 GHz and above (default: same as -g)
  -r      force srsue rf sample rate in Hz, srsue decimates in software
          (the ratio to the cell's sample rate must be an integer).
          Default with -d bladeRF: 30.72e6 (sample-rate changes take ~4 s
          on a bladeRF 2.0; 15 MHz cells, 23.04 MSPS, then fail)
  -p      frequency correction in ppm for SDR clock error, positive
          tunes higher (e.g. a HackRF whose clock is 20 ppm slow: -p 20)
          -p auto measures it on the band's LTE cells (HackRF, needs -b)
  -b      lte band
  -s      start earfcn
  -e      end earfcn
  -S      find carriers with hackrf_sweep instead of cell_search (HackRF
          only: -d soapy -a driver=hackrf; needs -b). With numpy the exact EARFCN is found with PSS/SSS,
          otherwise each carrier is tried on the 3 closest EARFCNs.
  -w      with -S: also run srsue on carriers >= 16 MHz wide (20 MHz cells).
          By default they are saved as detection-only readings (PCI and
          bandwidth, no SIBs): a HackRF (20 MSPS) cannot decode them
  -x      with -S: DL frequencies in MHz to skip, e.g. -x "796.0 806.0"
          (carriers already read in an overlapping band)
  -K      check a list of known EARFCNs for cells with PSS/SSS (HackRF,
          numpy), then run srsue only where there is one. EARFCNs advertised
          in SIB5 by the cells decoded are checked too. With -p auto the
          clock is measured in the same pass. Example: -K "6200 1875 2800"
  -W      with -K: EARFCNs known to be too wide for the SDR (20 MHz cells on
          a HackRF): saved as detection-only readings, no srsue
  -y      srsue retries for EARFCNs where PSS/SSS confirmed a cell but srsue
          did not decode SIB1 (the cell identity); retries run at the end
          (default: 1 with -K, or -S with numpy; 0 otherwise)
  -q      use explict list of earfcn's (avoid cell_search)
          example: -q "1300 1301 1302 1303"
  -n      no reqursive scan, do no scan cells from sib5
  -t      seconds srsue gets to decode anything (MIB) on an EARFCN
          (default: 30)
  -T      after each newly decoded MIB/SIB, srsue keeps listening for
          this many seconds more; it stops earlier once all SIBs
          scheduled in SIB1 are decoded (default: 30)
  -D      sqlite database to save results, one row per EARFCN
          (default: /vol/output/cells.sqlite)
  -R      readings database: one row per cell reading with location,
          CGI, PCI and RSRP (default: /vol/output/readings.sqlite)
  -L      location file written by the web app (browser or map position),
          used when gpsd has no fix (default: /tmp/lte_location.json)
```

Examples:
```bash
./sib-scan.sh -b 3                       # whole band 3, then SIB5 neighbours
./sib-scan.sh -b 3 -s 1300 -e 1400       # part of band 3
./sib-scan.sh -s 1300 -e 1400            # band is derived from the EARFCNs
./sib-scan.sh -q "1300 1301 1302 1303"   # explicit EARFCNs
./sib-scan.sh -b 3 -D /tmp/myoutput.sqlite
```

### Timeouts

For each EARFCN, srsue runs until one of these happens:

- **nothing decoded within `-t` seconds** (default 30): no cell there, or too
  weak;
- **no new MIB/SIB for `-T` seconds** (default 30): every newly decoded MIB or
  SIB restarts this countdown, so srsue keeps going while it is still making
  progress and stops once it has been quiet for `-T` seconds; right after the
  MIB the countdown is only 10 s until SIB1 arrives (SIB1 is sent every 80 ms,
  so it normally follows within 1–2 s);
- **everything expected is decoded**: RSRP, MIB, SIB1, SIB2 and every SIB that
  SIB1 schedules. This is the usual case for a good cell (~1 minute).

The total time per EARFCN is therefore at most about `-t` + (number of SIBs ×
`-T`), but in practice it ends as soon as the SIB list is complete.

When PSS/SSS has confirmed a cell on an EARFCN (`-K`, or `-S` with numpy) and
srsue does not decode its SIB1 (no MIB, or a MIB without SIB1 and so without
cell identity), the EARFCN is tried once more at the end of the scan (`-y` sets
the number of retries); the retry completes the same reading row. A failed attempt costs `-t` plus srsue's
start-up (~10–15 s). SIBs are
repeated every 80 ms to a few seconds, so `-T 30` leaves room for decoding
errors; lower it to scan faster at the risk of missing a rarely sent SIB.

## Reading the results

```bash
cd /vol
python3 dbparsers/list-cells.py -d ./output/cells.sqlite   # band, EARFCN, RSRP, decoded SIBs
```
![cell basic info](1.png)

```bash
python3 dbparsers/get-info.py -d ./output/cells.sqlite     # SIB3/SIB5 info per EARFCN
```
![cell basic info](2.png)

```bash
python3 dbparsers/get-sib.py -d ./output/cells.sqlite -e 6200 -s sib1   # one SIB as JSON
python3 dbparsers/get-arfcns.py -d ./output/cells.sqlite                # all scanned EARFCNs
```

Rescan the EARFCNs of an earlier scan:
```bash
./sib-scan.sh -d soapy -a "rxant=LNAW" -g 40 -q "$(python3 dbparsers/get-arfcns.py -d ./output/cells.sqlite)"
```

## Helper scripts

| Script | Purpose |
|---|---|
| `vol/scripts/sweep_candidates.py -b <band>` | HackRF sweep: carriers and their EARFCNs (`-r` exact EARFCN + PCI, `-v` details) |
| `vol/scripts/calibrate_ppm.py -b <band>` | HackRF clock error in ppm, measured on real cells |
| `vol/scripts/lte_pss.py` | PSS/SSS search on raw IQ (library used by the two above) |
| `vol/scripts/earfcn_to_freq.py <earfcn>` | EARFCN → downlink frequency in Hz |
| `lte_sib_decoder -e <earfcn> -d bladeRF -r 30.72e6 -g <gain> [-v]` | (in the image) decode one carrier's MIB/SIBs without srsue; `-s` reads "earfcn gain offset_hz logfile" lines on stdin (how `sib-scan.sh` uses it), `-v` shows the cell search and SI decoding |
| `vol/helpers/fftw-warmup.sh [ue.conf]` | compute and save srsue's FFTW plans without an SDR (`sib-scan.sh` runs it at start; ~1 s once saved) |
| `vol/helpers/srsue-debug.sh <earfcn> <gain> [srsue args]` | run srsue for 15 s with verbose logs, show sync peaks and decoded messages (`DEV=bladeRF ARGS= SECS=25` for a bladeRF) |
| `vol/scripts/readings_db.py` | readings database schema, SIB1 → CGI decoding, `new-scan`/`set-ppm`/`end-scan` commands |
| `vol/scripts/location.py` | current position: gpsd, else the web app's location file |
| `vol/webapp/server.py` | the web app (`--port`, `--db` readings database, `--learned` learned-EARFCN file, `--tracks` track descriptions file) |
| `vol/scripts/gsm_scan.py [--sdr hackrf] [--bands 900 1800]` | 2G scan: GSM-900/DCS-1800 cells into the readings database (see [2G (GSM)](gsm.md#2g-gsm)) |
| `vol/scripts/gsm_decode.py <file.iq> -f <Hz> -r <rate>` | decode every GSM BCCH in a capture file (library used by `gsm_scan.py`; numpy version of `gsm_decoder`) |
| `gsm_decoder -i <file.iq> -f <Hz> -r <rate> -a "<arfcns>"` | (in the image) the GSM decoder in C++: one JSON line per cell, SI messages as hex |
| `vol/scripts/wide_chunks.py -b <band>` | split a band into the wide captures used by `sib-scan.sh -S` with a bladeRF (centre and EARFCN range per capture) |
| `vol/scripts/check_earfcns.py -e "<earfcns>"` | check EARFCNs for cells with PSS/SSS, measure the clock (`-p auto`) |
| `vol/webapp/demo/make_demo_db.py <db> [tracks.json]` | readings database with fictitious data (test PLMN 001-01, a made-up drive), for demos and screenshots |
| `vol/webapp/demo/screenshots.js <url> <dir>` | takes the web app pictures of `doc/` from a server running on the demo database (see [Screenshots for the docs](webapp.md#screenshots-for-the-docs)) |

## Known limitations

- 20 MHz cells on a HackRF are saved as detection-only readings (no SIBs).
- `cell_search` with a HackRF remains unreliable; use `-S`.
- `-p auto` needs LTE cells on the chosen band, and calibration on bands
  above ~1.5 GHz is ambiguous for clocks more than ~25 ppm off.
- The first `sib-scan.sh` run on a new machine, or in a container without the
  `srsran-home` volume (e.g. `run.sh`), first computes srsue's FFTW plans:
  a few seconds on x86, ~20 min on an ARM64 VM. `docker compose run`/`up`
  keep them in the `srsran-home` volume.
- A `sib-scan.sh` call rejected by the cell_search checks is still recorded as
  an empty scan in `readings.sqlite`.
- A reading's band comes from its EARFCN; the band a cell announces in SIB1
  (`freqBandIndicator`) is not checked.
- A sweep sometimes misses a lightly loaded carrier that other sweeps find
  (seen once for a 20 MHz B3 carrier); scanning the band again picks it up.
- The Portugal preset's band list is based on the bands Portuguese operators
  hold; bands without LTE cells just cost a calibration/sweep (~30 s).
