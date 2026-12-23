# CellCensus

*Formerly "LTE cell scanner and MIB/SIB parser" (repository `lte-sib-parser`).*

Passively finds cellular cells and decodes their broadcast system information with an SDR, storing
everything in SQLite together with the location of each reading. Nothing is ever transmitted.

| | What is read | With | Needs |
|---|---|---|---|
| **4G LTE** | MIB, SIB1-SIB13, CGI, PCI, RSRP | srsRAN `cell_search` + patched receive-only `srsue`, or with a bladeRF its own `lte_sib_decoder` | HackRF, bladeRF, LimeSDR, USRP |
| **2G GSM** (900/1800) | BSIC, MCC/MNC, LAC, CI, system information, RSSI | `gsm_decoder` on wide captures | bladeRF (HackRF written, untested) |
| **5G NR** (FR1) | SSB, PCI, RSRP, MIB, SIB1 (PLMN, TAC, NCI), SIB2-5 | `nr_ssb_scan` on 30.72 MSPS captures | bladeRF |

A local [web app](doc/webapp.md) runs the scans and shows readings in a table and on a map.
This is a fork of [godfuzz3r/lte-sib-parser](https://github.com/godfuzz3r/lte-sib-parser); what it adds
(HackRF and bladeRF support, sweep and known-carrier scans, clock calibration, readings database, GSM and NR,
web app) is listed with its reasons in [Changes and design decisions](doc/DECISIONS.md).

![Web app with demo data](doc/webapp.png)
*The web app on a made-up drive (fictitious data): the route coloured by signal strength, one reading per cell and place.*

The web app also has views for **Tracks** (every drive with distance, speed and cells per technology), **Best cells**
(the strongest cells around a point, ranked per operator and technology, with their reselection priority) and a
**Summary**, plus a **driving mode** that shows only the map and big numbers while a run is going.
See the [screenshots](doc/webapp.md#screenshots).

> **srsue never transmits.** `worker/rx_only.patch` turns srsue's radio TX functions into no-ops. The
> upstream project relied on `sib_logger.patch` for this, but that patch only changes log levels: srsue would
> attempt an RRC connection (PRACH) through the SDR's TX port. The bladeRF TX module is never enabled either.

## Quick start

Everything runs in a Docker image; the host needs Docker with the compose plugin, git and USB access to the
SDR ([installation](doc/install.md), per distribution).

```bash
git clone https://github.com/oicnanev/cellcensus.git
cd cellcensus
docker compose build        # compiles srsRAN and the decoders, takes a while
```

**Web app** (recommended): `docker compose up webapp`, then open <http://localhost:8080>. To start it at boot see
[Run at boot](doc/webapp.md#run-at-boot-systemd).

**Command line**: `docker compose run --rm worker` (the `vol/` folder is mounted at `/vol`), then:
```bash
./sib-scan.sh -h
./sib-scan.sh -S -p auto -d soapy -a "driver=hackrf" -g 56 -b 20        # HackRF, band 20
./sib-scan.sh -K "$(grep -o '^[0-9]*' helpers/earfcns/portugal.txt)" -p auto -d bladeRF -g 30 -G 40   # bladeRF, known carriers
python3 scripts/gsm_scan.py                                              # 2G, bladeRF
python3 scripts/nr_scan.py --si                                          # 5G, bladeRF
```
Results go to `vol/output/` (ignored by git: readings reveal where they were made).

**After a `git pull`, rebuild the image** when anything under `worker/` changed (decoders and srsRAN patches are
compiled into it), then restart the web app:
```bash
git pull && docker compose build && sudo systemctl restart cellcensus-webapp
```
The scripts in `vol/` are used straight from the checkout, so without the rebuild they can ask old binaries for
options they do not have; `sib-scan.sh` warns about this and falls back to srsue.

## Supported SDRs

| SDR | Status | Notes |
|---|---|---|
| bladeRF 2.0 micro | tested (xA5, firmware v2.6.0, FPGA v0.16.0) | 4G with 20 MHz cells, 2G and 5G; `-d bladeRF`, see [SDRs](doc/sdrs.md#bladerf-usage) |
| HackRF One | tested (B20, B3, ...) | 4G up to 10 MHz cells, `-d soapy -a "driver=hackrf"`, ~20 ppm clock, see [SDRs](doc/sdrs.md#hackrf-usage) |
| LimeSDR Mini / USB | tested upstream | `-d soapy -a "rxant=LNAW"` |
| RTL-SDR | not usable for SIBs | ≤2.4 MSPS |
| USRP (and B210 clones) | should work (srsRAN supports it) | see [USRP clones](doc/sdrs.md#usrp-clones) |
| bladeRF (1st gen) | should work (same plugin) | not tested |

Gain and antenna settings decide whether cells decode at all: [Gain and antennas](doc/sdrs.md#gain-and-antennas).

## Documentation

| Page | Content |
|---|---|
| [doc/install.md](doc/install.md) | Docker per distribution, host tools, GPS (gpsd, phone, USB 3 noise), RTL-SDR |
| [doc/lte-scan.md](doc/lte-scan.md) | How the 4G scan works, every `sib-scan.sh` option, timeouts, reading results, helper scripts, known limitations |
| [doc/sdrs.md](doc/sdrs.md) | HackRF, bladeRF, LimeSDR, USRP; gain and antennas; driving checklist (bladeRF in a VM) |
| [doc/webapp.md](doc/webapp.md) | The web app: screenshots, form, map and table, tracks, best cells, summary, driving mode, known EARFCNs, several bands, location, security, systemd |
| [doc/gsm.md](doc/gsm.md) | 2G (GSM-900/DCS-1800) |
| [doc/nr-5g.md](doc/nr-5g.md) | 5G NR: SSB, MIB, SIB1, SIB2-5 |
| [doc/database.md](doc/database.md) | The readings database: tables, columns, export |
| [doc/DECISIONS.md](doc/DECISIONS.md) | Changes and design decisions (numbered, with the reason for each) |

## License

AGPL-3.0, see [LICENSE](LICENSE). Based on
[godfuzz3r/lte-sib-parser](https://github.com/godfuzz3r/lte-sib-parser) and
[srsRAN_4G](https://github.com/srsran/srsRAN_4G).
