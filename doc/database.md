# Readings database

`vol/output/readings.sqlite` (option `-R`) keeps every reading instead of one
row per EARFCN, so the same cell read at different places or times gives
separate rows.

In the web app, **Export CSV** (next to the Scan filter) downloads the chosen
scan, or every scan with the filter on *all*: one row per reading with every
column (MIB, SIBs and GSM system information as JSON) plus the scan's start
and band, `rat` = `LTE`, `GSM` or `NR` (`/api/export.csv[?scan_id=N]`). **Clear DB…**
deletes every reading and scan after a confirmation (export first: it cannot
be undone); the Known EARFCNs list is kept, and it is refused while a scan
runs.

Table `scans`: `id`, `started`, `finished`, `band`, `ppm`, `args`.
Learned EARFCNs are kept apart, in `vol/output/earfcns_learned.json` (see
[Known EARFCNs](webapp.md#known-earfcns)), and so are the descriptions and favourites of tracks, in
`vol/output/tracks_meta.json` (keyed by the start of the track's first scan; no positions in it).

Table `readings`:

| Column | Content |
|---|---|
| `id`, `scan_id` | reading and scan |
| `time`, `updated` | first decoded message and last update (UTC, ISO 8601) |
| `earfcn`, `band`, `dl_freq_mhz` | carrier |
| `pci` | physical cell ID (from srsue) |
| `mcc`, `mnc`, `plmns` | first PLMN, and all PLMNs of a shared cell (`268-01 268-03`) |
| `tac` | tracking area code |
| `eci`, `enb_id`, `cell_id` | 28-bit E-UTRAN cell identity, split into eNB ID (`eci >> 8`) and cell ID (`eci & 0xff`) |
| `cgi` | cell global identity `MCC-MNC-ECI`, as phones show it (e.g. `268-02-26040502`) |
| `rsrp` | reference signal received power, dBm |
| `bandwidth_mhz` | channel bandwidth: from the MIB when decoded, else estimated by the sweep |
| `detection` | `srsue` or `decoder` (decoded), `pss` (found by its sync signals only, see below), `gsm` |
| `rat` | empty for LTE; `GSM` for a 2G cell, whose ARFCN is in `earfcn`, BSIC in `pci`, LAC in `tac`, CI in `cell_id`, CGI `MCC-MNC-LAC-CI` in `cgi`, RSSI in `rsrp`, band `GSM900`/`DCS1800` |
| `rat` (5G) | `NR` for a 5G cell: SSB NR-ARFCN in `earfcn`, PCI in `pci`, NCI in `cell_id`, CGI `MCC-MNC-NCI` in `cgi`, band `n78`... see [5G NR](nr-5g.md) |
| `rsrp_cal` | 1 when `rsrp` was calibrated (LTE decoder: channel-width term out, per-band offset in `vol/helpers/rsrp_offsets_lte.json`; NR: `rsrp_offsets_nr.json`), decisions 78/82 |
| `gsm` | 2G: BSIC, level (dBFS), frequency error and every decoded SI message (JSON: hex plus the parsed fields) |
| `lat`, `lon`, `accuracy_m`, `location_source`, `location_time` | position of the reading (see [Location](webapp.md#location)) |
| `mib`, `sib1` … `sib13` | decoded messages as JSON, as in `cells.sqlite` |

A `pss` reading is a carrier the sweep found and identified (EARFCN, PCI,
bandwidth, location) but did not decode, because the SDR cannot follow it: with
a HackRF, 20 MHz cells. It has no RSRP, CGI or SIBs. Columns added later
(`bandwidth_mhz`, `detection`, `rat`, `gsm`) are added to older databases
automatically. GSM readings are left out of the learned EARFCNs.

```bash
sqlite3 vol/output/readings.sqlite "SELECT time, earfcn, pci, cgi, rsrp, lat, lon FROM readings"
```
