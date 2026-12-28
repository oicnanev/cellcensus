# 2G (GSM)

`vol/scripts/gsm_scan.py` reads every GSM cell of GSM-900 (E-GSM, 925–960
MHz) and DCS-1800 (1805–1880 MHz) from a few wide captures: BSIC, MCC/MNC,
LAC, cell ID (CI) and the system information messages (SI1, SI2 with the
neighbour list, SI3, SI4, SI13, SI2bis/ter/quater), one reading per cell in
the [readings database](database.md#readings-database). Nothing is transmitted.

- **Web app**: mode *2G only (GSM 900/1800)*, or tick **Also 2G** to run it
  after any LTE scan (e.g. the known-EARFCN preset). Needs the SDR set to
  bladeRF or HackRF. The 2G part is a scan of its own: in the table's scan
  filter it is marked *2G* (choose *all* to see LTE and GSM together).
- **Command line** (inside the container):
  ```bash
  python3 scripts/gsm_scan.py                          # bladeRF, both bands
  python3 scripts/gsm_scan.py --sdr hackrf --ppm 17    # HackRF: pass its clock error
  python3 scripts/gsm_scan.py --bands 900 --gain-low 20
  ```
- **bladeRF**: 56 MSPS with a 50 MHz filter, so GSM-900 is one capture and
  DCS-1800 two, 3 s each (decision 92), all three in one `bladeRF-cli` session;
  each is decoded as soon as it is complete. Default gains 15 (900) and 30 (1800), for a Cisco LTE antenna
  (40 clipped at 1.8 GHz next to strong LTE carriers); a warning is printed
  when more than 0.2 % of the samples clip.
- **HackRF**: 20 MSPS, 3 + 5 captures; gains `24,16` / `32,20` (lna,vga,
  `LTE_HACKRF_LOW_GAIN` is honoured below 1 GHz). Give its clock error with
  `--ppm` (the web app passes the one measured by the LTE steps); without it
  the FCCH search covers ±45 kHz. **Not yet tested with a HackRF.**
- **Time**: 29 s for both bands through the open LTE decoder in the VM (six
  3 s captures, decision 92); the `bladeRF-cli` and HackRF paths are not
  re-measured since the captures became 3 s.
- **Decoder**: `gsm_decoder` (C++, FFTW, in the image) does the signal
  processing; `vol/scripts/gsm_decode.py` parses its SI messages, and is also
  a complete numpy version of the same decoder (used when `gsm_decoder` is
  missing or `LTE_GSM_NUMPY=1`; ~3x slower overall).
- Captures go to `/dev/shm` (docker-compose gives the containers 2 GB; `/tmp`
  otherwise): all captures of a scan at once, up to 2.6 GB (docker-compose
  gives 4 GB); the decoder needs another ~300 MB of RAM.
- `vol/scripts/gsm_decode.py` also decodes a capture file:
  `gsm_decode.py file.iq -f 942.5e6 -r 56e6 -w 50e6 -b 900` (`--int8` for a
  HackRF file), one JSON line per cell.

Finding the cells: the FCCH tone of a BCCH carrier is searched in every ARFCN
of the capture; strong carriers also give false tone-like hits, so only the
largest set of hits that falls on one 51-multiframe grid counts (decision 91),
and a cell is reported only after two SCH bursts that agree. A weak cell's
system information is also decoded from the sum of its repetitions (decision 92).

Limits: SI2 neighbour lists are decoded only in the "bit map 0" format
(GSM-900); other formats (range 128/256/512/1024, variable bit map, used on
DCS-1800) are kept as hex. The level is in dBFS, not dBm (not calibrated).
GSM readings have a bandwidth of 0.2 MHz (every GSM carrier is 200 kHz wide;
filled in for older readings when the database is opened). Each GSM reading
has an **RSSI** (the BCCH carrier's power, what a phone
reports as RxLev) in dBm in the `rsrp` column, shown in the table's
*RSRP / RSSI* column and exported: the level in dBFS minus the capture gain,
with srsue's offset (`dBFS + 30 - (gain + 62)`, `readings_db.gsm_rssi`). It is
not calibrated: compare GSM readings of one SDR with each other, not with the
LTE RSRP, which srsRAN takes after an unnormalised FFT and comes out tens of dB
higher (e.g. -35 dBm LTE next to -82 dBm GSM). Readings saved before it are
filled in from their level and the scan's gain when the database is opened.
Cells weaker than ~-70 dBFS give the BSIC but often no SI3; the web
app shows them as "BSIC only (weak signal)" (or "no SI3" when other SI
decoded). They are GSM cells, not 3G: the BSIC comes from the SCH, found via
the FCCH tone, and a UMTS carrier (5 MHz of WCDMA) has neither. A cell next to
a stronger one (e.g. 200 kHz away) can also stop at the BSIC. 3G is not
supported.
