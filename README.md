# CellCensus

*Formerly "LTE cell scanner and MIB/SIB parser" (repository `lte-sib-parser`).*

Passively finds cellular cells (LTE and GSM) and decodes their broadcast
system information (LTE MIB, SIB1–SIB13; GSM system information) with an SDR,
storing everything in SQLite, with the location of each reading. It combines
srsRAN's `cell_search` with a patched, **receive-only** `srsue` (and, with a
bladeRF, its own decoder). GSM cells (2G, 900/1800 MHz) are read too: see
[2G (GSM)](#2g-gsm).

This is a fork of [godfuzz3r/lte-sib-parser](https://github.com/godfuzz3r/lte-sib-parser)
that adds HackRF One support, fixes srsue transmitting, adds a sweep-based
scan mode with automatic clock calibration, a readings database with location
and cell identity, and a local [web app](#web-app) with a live map. Every
change is listed in
[Changes and design decisions](#changes-and-design-decisions).

![Web app with demo data](doc/webapp.png)
*The web app ([below](#web-app)), with fictitious demo data.*

> **srsue never transmits.** `worker/rx_only.patch` turns srsue's radio TX
> functions into no-ops. The upstream project relied on `sib_logger.patch` for
> this, but that patch only changes log levels: srsue would attempt an RRC
> connection (PRACH) through the SDR's TX port.

## How it works

`vol/sib-scan.sh` drives the scan:

1. **Find a cell**
   - default: `cell_search` walks the band EARFCN by EARFCN until it finds a cell;
   - `-K "e1 e2 …"` (HackRF): a list of known EARFCNs is checked for cells with
     PSS/SSS, and EARFCNs advertised in SIB5 are added (see [Known EARFCNs](#known-earfcns));
   - `-S` (HackRF): `hackrf_sweep` measures the whole band, LTE carriers are
     found in the spectrum and their exact EARFCN is confirmed with PSS/SSS;
   - `-q "e1 e2 …"`: an explicit list of EARFCNs.
2. **Decode**: srsue is started on the EARFCN and `parse_save_sib.py` reads
   its log, saving MIB, RSRP and SIBs to SQLite (see [Timeouts](#timeouts)):
   one row per EARFCN in `cells.sqlite`, and one row per reading, with
   location, CGI and PCI, in `readings.sqlite` (see [Readings database](#readings-database)).
3. **Follow neighbours**: EARFCNs listed in SIB5 are scanned the same way,
   recursively (disable with `-n`).
4. With `cell_search`, the band search resumes where it stopped until the
   end of the range.

## Supported SDRs

| SDR | Status | Notes |
|---|---|---|
| LimeSDR Mini / USB | tested upstream | `-d soapy -a "rxant=LNAW"` |
| HackRF One | tested in this fork (B20, B3) | `-d soapy -a "driver=hackrf"`, see [HackRF usage](#hackrf-usage) |
| RTL-SDR | not usable for SIBs | ≤2.4 MSPS: not enough for any LTE cell's SIBs |
| USRP (and B210 clones) | should work (srsRAN supports it) | see [USRP clones](#usrp-clones) |
| bladeRF 2.0 micro | tested in this fork (xA5, firmware v2.6.0, FPGA v0.16.0) | `-d bladeRF`, decodes 20 MHz cells, see [bladeRF usage](#bladerf-usage) |
| bladeRF (1st gen, x40/x115) | should work (same srsRAN plugin) | not tested |

## Installation

Everything (drivers, srsRAN, Python) runs inside a Docker image. The host
needs Docker with the compose plugin, git, and access to the SDR over USB.

### Docker, compose and git

Tested on Arch Linux. The other commands use each distribution's standard
packages and were not tested with this project.

**Arch Linux / Manjaro**
```bash
sudo pacman -S docker docker-compose docker-buildx git
```

**Ubuntu 22.04 / 24.04**
```bash
sudo apt update
sudo apt install docker.io docker-compose-v2 git
```

**Debian 12**: Debian's own `docker-compose` package is the old v1, so use
Docker's repository: follow <https://docs.docker.com/engine/install/debian/>
(installs `docker-ce` and `docker-compose-plugin`), then:
```bash
sudo apt install git
```

**Fedora**
```bash
sudo dnf install moby-engine docker-compose git
```
(or Docker's own packages: <https://docs.docker.com/engine/install/fedora/>)

**openSUSE Tumbleweed / Leap**
```bash
sudo zypper install docker docker-compose git
```

Then, on every distribution, start Docker and allow your user to use it:
```bash
sudo systemctl enable --now docker
sudo usermod -aG docker $USER
```
Log out and back in (or reboot) so the `docker` group applies to all your
programs; `newgrp docker` only applies to the current terminal.

### Optional host tools

Not needed to run the project (the image has them), but handy to check that
the SDR is seen by the host:

| Distribution | Command |
|---|---|
| Arch | `sudo pacman -S hackrf usbutils` |
| Ubuntu / Debian | `sudo apt install hackrf usbutils` |
| Fedora | `sudo dnf install hackrf usbutils` |
| openSUSE | `sudo zypper install hackrf usbutils` |

```bash
lsusb            # the SDR should be listed
hackrf_info      # HackRF only
```

### GPS receiver (optional)

With a GPS receiver and `gpsd` on the host, every reading gets a GPS position;
otherwise the web app uses the browser's position or one set on the map (see
[Location](#location)).

| Distribution | Command |
|---|---|
| Arch | `sudo pacman -S gpsd` |
| Ubuntu / Debian | `sudo apt install gpsd gpsd-clients` |
| Fedora | `sudo dnf install gpsd gpsd-clients` |
| openSUSE | `sudo zypper install gpsd` |

Point gpsd at the receiver (often `/dev/ttyACM0` or `/dev/ttyUSB0`): on
Debian/Ubuntu set `DEVICES="/dev/ttyACM0"` in `/etc/default/gpsd`, on other
distributions in `/etc/gpsd` or `/etc/sysconfig/gpsd`. Then:
```bash
sudo systemctl enable --now gpsd
gpspipe -w -n 10 | grep TPV      # should show "mode":2 or 3 with lat/lon
```
gpsd listens on `127.0.0.1:2947`; the container reaches it through the host
network.

**Receivers with a Prolific PL2303** (USB `067b:2303`, e.g. GlobalSat BU-353
and other SiRF Star III units, `/dev/ttyUSB0`): the gpsd package leaves the
hotplug rule for this generic USB-serial chip commented out, so gpsd drops the
receiver when it is unplugged and does not take it back. Enable it for the
PL2303 only:
```bash
echo 'SUBSYSTEM=="tty", KERNEL=="ttyUSB*", ATTRS{idVendor}=="067b", ATTRS{idProduct}=="2303", SYMLINK+="gps%n", TAG+="systemd", ENV{SYSTEMD_WANTS}+="gpsdctl@%k.service"' | sudo tee /etc/udev/rules.d/61-gpsd-pl2303.rules
sudo udevadm control --reload && sudo systemctl restart gpsd
```
Several sources can be listed, first preferred:
`DEVICES="/dev/ttyUSB0 udp://0.0.0.0:29998"`.

**Keep the GPS receiver away from USB 3.** USB 3 ports, cables and devices
radiate broadband noise around 1.5 GHz, where GPS L1 is (1575 MHz). Next to
the MacBook and the bladeRF (USB 3, ~120 MB/s), two SiRF III receivers saw no
satellite at all for 25 minutes, even outside the window and after cold and
factory resets; on a 2 m USB 2 extension one had a 3D fix in 15 s (4
satellites, SNR 30-35 dB). Without a fix these receivers report their
firmware's default date (June 2026), not an error in the system clock.

**A phone's GPS instead of a receiver** (e.g. on a MacBook, which has no GPS:
its location is Wi-Fi based). On Android, *GPSd Forwarder* (F-Droid, open
source) sends the phone's NMEA by UDP to a host and port. gpsd reads it with:
```bash
# /etc/default/gpsd
DEVICES="udp://0.0.0.0:29998"
GPSD_OPTIONS="-n"
```
If the scanner runs in a VM behind NAT (UTM's *Shared Network*, VM at e.g.
192.168.64.3), the phone cannot reach the VM: point the app at the Mac's IP
(`ipconfig getifaddr en0`, Mac and phone on the same Wi-Fi or the phone's
hotspot) and relay on the Mac with
`socat -u UDP-RECV:29998 UDP-SENDTO:192.168.64.3:29998` (`brew install socat`).
Check with `gpspipe -w -n 5` (TPV with `"mode":3`). Take the app out of
Android's battery optimisation: when it pauses, readings fall back to the
browser position. Measured indoors: 3D fix, ±27-49 m; better outdoors.

### RTL-SDR dongles

The kernel's DVB-T driver grabs RTL2832 dongles; blacklist it so SDR software
can use them:
```bash
echo -e "blacklist dvb_usb_rtl28xxu\nblacklist rtl2832\nblacklist rtl2830" | sudo tee /etc/modprobe.d/blacklist-rtlsdr.conf
sudo modprobe -r dvb_usb_rtl28xxu rtl2832
```

## Build and run

```bash
git clone https://github.com/oicnanev/cellcensus.git
cd cellcensus
docker compose build        # compiles srsRAN, takes a while
```

Connect the SDR, then open a shell in the container (the `vol/` folder is
mounted at `/vol`):
```bash
docker compose run --rm worker
```
or with `./run.sh`, which also forwards the X11 socket and PulseAudio. Nothing
in the scan needs a GUI; if you need one, allow only the container's root user
with `xhost +SI:localuser:root` (see [decision 12](#changes-and-design-decisions)).

Inside the container:
```bash
./sib-scan.sh -h
./sib-scan.sh -d soapy -a "rxant=LNAW" -b 3                             # LimeSDR
./sib-scan.sh -S -p auto -d soapy -a "driver=hackrf" -g 56 -b 20        # HackRF
```

Results are written to `vol/output/` (ignored by git).

**After a `git pull`, rebuild the image** when anything under `worker/`
changed (the decoders and srsRAN patches are compiled into it), then restart
the web app:
```bash
git pull && docker compose build && sudo systemctl restart cellcensus-webapp
```
The scripts in `vol/` are used straight from the checkout, so without the
rebuild they can ask the old binaries for options they do not have;
`sib-scan.sh` warns about this and falls back to srsue.

Or start the [web app](#web-app):
```bash
docker compose up webapp          # then open http://localhost:8080
```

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

## HackRF usage

The HackRF One works through soapy, with some limits:

- **Max 20 MSPS**: SIBs can be decoded from cells up to 10 MHz (15.36 MSPS).
  15/20 MHz cells are found by the sweep and srsue may decode their MIB, but
  it cannot follow them to read SIBs.
- **Clock error**: HackRF crystals can be ~20 ppm off (16 kHz at 800 MHz,
  38 kHz at 1.9 GHz), beyond what srsRAN's cell search tolerates (a few kHz).
  Pass `-p <ppm>`, or `-p auto` to measure it on the band's cells.
- **cell_search is unreliable** with a HackRF (see [decisions](#changes-and-design-decisions)):
  use `-S`.
- **8-bit ADC**: gain matters. `-g 56` worked on B20 (800 MHz); B3 (1.8 GHz)
  needed `-g 70` with the stock antenna. With a Cisco 4G-LTE-ANTM-D at a
  strong-signal site: `-g 44 -G 56`, and `LTE_HACKRF_LOW_GAIN=24,16` for the
  PSS/SSS captures below 1 GHz.

Scan a band, calibrating the clock on the same band:
```bash
./sib-scan.sh -S -p auto -d soapy -a "driver=hackrf" -g 56 -b 20
./sib-scan.sh -S -p auto -d soapy -a "driver=hackrf" -g 70 -b 3
```

Or measure the clock error once (it drifts ~1 ppm with temperature) and reuse it:
```bash
python3 scripts/calibrate_ppm.py -b 20       # prints e.g. 20.52; prefer B20/B8
./sib-scan.sh -S -p 20.52 -d soapy -a "driver=hackrf" -g 70 -b 3
```

Measured on the author's setup: B20 (3 × 10 MHz carriers) and B3 (10 MHz
carrier) decoded MIB and SIB1–5, 7; each cell takes about a minute.

## Web app

A local web page to run scans and watch them live:

```bash
docker compose build              # once
docker compose up webapp          # Ctrl+C to stop
```
Open <http://localhost:8080>. It shows:

- **Scan form**: mode (sweep, cell_search, EARFCN list), band, device, gain,
  clock ppm (`auto` or a number), timeouts, SIB5 neighbours; **Run** / **Stop**.
  The **SDR** selector (HackRF One, bladeRF 2.0, Other) fills in device, device
  args, gains, `-t`/`-T` and the HackRF capture gain with the values measured
  for that SDR with a Cisco LTE antenna (see [Gain and antennas](#gain-and-antennas));
  every field stays editable and the choice is remembered. The mode and band
  are remembered too; a new browser starts on "Portugal (known EARFCNs, fast)".
  The band can also be a preset or a custom list, see [Several bands](#several-bands).
- **Activity**: the scan's live output, in a panel that opens like Known
  EARFCNs (closed by default; opening it jumps to the latest lines). The
  current task and EARFCN are always shown in the header.
- **Operators** in the PLMNs column: a coloured badge per PLMN (268-01
  Vodafone, 268-02 DIGI, 268-03 NOS, 268-06 MEO; both for RAN sharing, e.g.
  `268-01 268-03`), with the code in its tooltip; any other PLMN (e.g. abroad)
  is shown as its code. The database and the CSV keep the codes. Logo files named by PLMN in
  `vol/webapp/static/logos/` (`268-01.svg`, `.png`, ...) replace the badges;
  they stay out of git (trademarks, public repository). Page only: nothing in
  the database, no effect on scanning.
- **Repeat until Stop** (tick box above Run): the server starts the same scan
  again as soon as it ends, e.g. while driving; each run is its own scan in the
  database. Unticked during a run, that run is the last; Stop ends it at once.
  A run that fails within 15 s (SDR unplugged) is not repeated. Not remembered
  across page reloads. The stopwatch shows the run: `⏱ 12:40 · run 7 1:05 ↻`.
- **Stopwatch** in the header: elapsed time of the run and of the current band
  while scanning (the step: `B20`, `LTE` for an EARFCN list or preset, `2G`),
  then `last run 13:46 (6 bands)` or `(6 bands, with 2G)`. The scan filter shows each
  band's duration.
- **Theme** button in the header: Auto (follows the system), Light or Dark;
  the choice is kept in the browser. In dark mode the map tiles are darkened.
- **Known EARFCNs** panel (collapsed): every EARFCN the known-EARFCN preset
  will check, with band, frequency, bandwidth, where it came from (list file,
  read, advertised in SIB5) and when a cell was last read on it.

Optional URL parameters: `?view=lat,lon,zoom` opens the map at that view and
keeps it (e.g. `http://localhost:8080/?view=38.708,-9.137,17`), and
`?theme=light|dark` overrides the theme for that page load without saving it.
- **Map**: your current position (with its accuracy) and one marker per place
  where readings were made, coloured by the best RSRP there; click it for the
  list of cells.
- **Readings table**: time, band, downlink frequency, bandwidth, EARFCN, PCI,
  CGI, PLMNs, TAC, eNB ID, cell ID, RSRP, decoded SIBs (or *detected only*) and
  location, updated live. GSM cells share the columns: ARFCN, BSIC, LAC and
  their SI messages. Click a column header to sort by it, click again to
  reverse (▲/▼); empty values always go last and the choice is remembered; filter by scan; click a row
  for every field and the full MIB/SIB contents.

Only one scan runs at a time (the SDR can't be shared). The server is
`vol/webapp/server.py`, Python standard library only; live updates use
Server-Sent Events.

### Known EARFCNs

The preset **Portugal (known EARFCNs, fast)** skips the band sweeps. It checks
a list of EARFCNs for cells and runs srsue only where it finds one:

1. The list is `vol/helpers/earfcns/portugal.txt` plus every EARFCN learned
   so far: read directly or advertised in any cell's SIB5, in any earlier scan
   anywhere. Learned EARFCNs are kept in `vol/output/earfcns_learned.json`
   (first/last reading, last SIB5 advertisement, bandwidth, operators), which is
   updated from the readings database at the start and end of every run and
   survives deleting the readings. So a carrier found in another city is
   checked in every later run. To forget them, delete that file too.
2. Each EARFCN gets a PSS/SSS check (~1 s of capture each, analysed in
   parallel). Since the EARFCN is exact, the offset measured on each cell is
   the clock error, so `ppm auto` is measured in the same pass on any band.
3. srsue runs on the EARFCNs with a cell, using *Gain* below 1 GHz and
   *Gain ≥ 1 GHz* above. EARFCNs known to be 20 MHz wide (from an earlier MIB
   or sweep) are saved as detected only.
4. EARFCNs that the decoded cells advertise in SIB5 and that were not checked
   yet are checked and read before the run ends, so in a new area the local
   cells extend the list.

The list file was cross-checked with the carrier centre frequencies that the
[Portugal Towers](https://portugaltowers.eu/espetro) community measured
nationwide (September 2026): the 19 EARFCNs learned from SIB5 at one place
matched every carrier listed for B20, B8, B3, B1 and B7, and the two B28
carriers there (EARFCN 9359, 9468) were added. That site only lists carriers
seen in at least 27 cells and gives centres, not bandwidths.

**The list is not complete and cannot be.** A cell's SIB5 lists the
frequencies its operator uses *in that area*; other areas may use other
carriers (the list already has two B8 carriers 1 MHz apart, 3475 and 3485,
which cannot both be in use at one place), an operator never decoded
contributes nothing, and operators refarm spectrum over time. Run the
**Portugal sweep** preset now and then, or in a new region, to find carriers
nobody advertised; its readings then join the list.

From the command line:
```bash
./sib-scan.sh -K "$(grep -o '^[0-9]*' helpers/earfcns/portugal.txt)" -W "500 1700" \
    -p auto -d soapy -a "driver=hackrf" -g 56 -G 70
```

### Several bands

The **Band** list starts with presets and ends with **Custom list…** (e.g.
`20 3 7`). The preset **Portugal sweep: B20, B8, B28, B3, B1, B7** covers the FDD bands
Portuguese operators use for LTE; B38 (TDD) is left out because the PSS/SSS
detector assumes FDD.

The bands are scanned one after another, in the order given, each as its own
`sib-scan.sh` run and its own entry in `scans`:

- **Gain**: *Gain* is used below 1 GHz and *Gain ≥ 1 GHz* above (with the
  author's HackRF, 56 on B20 and 70 on B3); leave the second empty to use one
  gain everywhere.
- **Clock**: with `auto`, the clock error is measured on the first band that
  has LTE cells and reused for the rest, since calibration on high bands is
  ambiguous for large errors. Put a low band first.
- **Overlapping bands**: B28's downlink (758–803 MHz) includes the lower part of
  B20 (791–821 MHz). Carriers already read in an earlier band are passed to the
  next sweeps with `-x` and skipped, so a B20 cell is not read again as B28.
- **Stop** ends the current band and the rest of the list.

Bands cannot run in parallel on one SDR: a HackRF has a single tuner and a
single USB stream, and only one program can open it at a time. Parallel bands
would need one SDR per band.

### Location

Each reading stores the position at the moment its first message was decoded,
from exactly one source, in this order:

1. **gpsd**, when its last 2D/3D fix is at most 30 s old (see
   [GPS receiver](#gps-receiver-optional)); the reading keeps that fix's time;
2. otherwise the **browser's geolocation**, which on a laptop is Wi-Fi based
   (typically 20–100 m); the browser asks for permission first;
3. if that is missing or not good enough, **Correct on map** and click where you
   are: this manual position is kept until you press **Use browser** again.

While gpsd has a fix, the browser and map buttons are disabled. The source
(`gpsd`, `browser` or `manual`) and accuracy are saved with every reading.
Scans run from the command line use gpsd, or the last browser/map position if
the web app is running.

### Security and privacy

- The server listens on `127.0.0.1` only: it can start the SDR, so it is not
  exposed to the network.
- Requests that change state must be JSON and addressed to `localhost`, so a
  web page open in another tab cannot start or stop scans (no CSRF, no DNS
  rebinding).
- Map tiles come from OpenStreetMap's servers, which therefore see which area
  the map shows. Everything else stays on your machine; `vol/output/` is
  ignored by git because readings reveal where they were made.

### Run at boot (systemd)

To start the web app automatically when the machine boots:
```bash
docker compose build                   # the service does not build the image
sudo systemd/install-service.sh        # install, enable and start
```
The script writes `/etc/systemd/system/cellcensus-webapp.service` from
`systemd/cellcensus-webapp.service.in` (filling in this folder and the path
of `docker`), enables `docker.service`, and enables and starts the unit, which
runs `docker compose up --no-build webapp` in this folder after Docker starts.

```bash
systemctl status cellcensus-webapp
journalctl -u cellcensus-webapp -f          # server log
sudo systemctl stop cellcensus-webapp       # stop until next boot
sudo systemd/install-service.sh --uninstall     # remove
```
Moving the project folder requires running the install script again. Stop a
web app started by hand (`docker compose stop webapp`) before installing, or
the two will compete for port 8080.

## 2G (GSM)

`vol/scripts/gsm_scan.py` reads every GSM cell of GSM-900 (E-GSM, 925–960
MHz) and DCS-1800 (1805–1880 MHz) from a few wide captures: BSIC, MCC/MNC,
LAC, cell ID (CI) and the system information messages (SI1, SI2 with the
neighbour list, SI3, SI4, SI13, SI2bis/ter/quater), one reading per cell in
the [readings database](#readings-database). Nothing is transmitted.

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
  DCS-1800 two, 1.2 s each, all three in one `bladeRF-cli` session (6.1 s);
  each is decoded as soon as it is complete. Default gains 15 (900) and 30 (1800), for a Cisco LTE antenna
  (40 clipped at 1.8 GHz next to strong LTE carriers); a warning is printed
  when more than 0.2 % of the samples clip.
- **HackRF**: 20 MSPS, 3 + 5 captures; gains `24,16` / `32,20` (lna,vga,
  `LTE_HACKRF_LOW_GAIN` is honoured below 1 GHz). Give its clock error with
  `--ppm` (the web app passes the one measured by the LTE steps); without it
  the FCCH search covers ±45 kHz. **Not yet tested with a HackRF.**
- **Time**: ~10 s for both bands with a bladeRF on a 4-core i7-8550U; 25–30
  cells, 23–24 with the full CGI (`MCC-MNC-LAC-CI`), at a site with three
  operators on GSM-900 and one on DCS-1800.
- **Decoder**: `gsm_decoder` (C++, FFTW, in the image) does the signal
  processing; `vol/scripts/gsm_decode.py` parses its SI messages, and is also
  a complete numpy version of the same decoder (used when `gsm_decoder` is
  missing or `LTE_GSM_NUMPY=1`; ~3x slower overall).
- Captures go to `/dev/shm` (docker-compose gives the containers 2 GB; `/tmp`
  otherwise): up to three captures of 280 MB at a time; the decoder needs
  another ~300 MB of RAM.
- `vol/scripts/gsm_decode.py` also decodes a capture file:
  `gsm_decode.py file.iq -f 942.5e6 -r 56e6 -w 50e6 -b 900` (`--int8` for a
  HackRF file), one JSON line per cell.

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
Cells weaker than ~-70 dBFS give the BSIC but often no SI3 in 1.2 s; the web
app shows them as "BSIC only (weak signal)" (or "no SI3" when other SI
decoded). They are GSM cells, not 3G: the BSIC comes from the SCH, found via
the FCCH tone, and a UMTS carrier (5 MHz of WCDMA) has neither. A cell next to
a stronger one (e.g. 200 kHz away) can also stop at the BSIC. 3G is not
supported.

## Readings database

`vol/output/readings.sqlite` (option `-R`) keeps every reading instead of one
row per EARFCN, so the same cell read at different places or times gives
separate rows.

In the web app, **Export CSV** (next to the Scan filter) downloads the chosen
scan, or every scan with the filter on *all*: one row per reading with every
column (MIB, SIBs and GSM system information as JSON) plus the scan's start
and band, `rat` = `LTE` or `GSM` (`/api/export.csv[?scan_id=N]`). **Clear DB…**
deletes every reading and scan after a confirmation (export first: it cannot
be undone); the Known EARFCNs list is kept, and it is refused while a scan
runs.

Table `scans`: `id`, `started`, `finished`, `band`, `ppm`, `args`.
Learned EARFCNs are kept apart, in `vol/output/earfcns_learned.json` (see
[Known EARFCNs](#known-earfcns)).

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
| `gsm` | 2G: BSIC, level (dBFS), frequency error and every decoded SI message (JSON: hex plus the parsed fields) |
| `lat`, `lon`, `accuracy_m`, `location_source`, `location_time` | position of the reading (see [Location](#location)) |
| `mib`, `sib1` … `sib13` | decoded messages as JSON, as in `cells.sqlite` |

A `pss` reading is a carrier the sweep found and identified (EARFCN, PCI,
bandwidth, location) but did not decode, because the SDR cannot follow it: with
a HackRF, 20 MHz cells. It has no RSRP, CGI or SIBs. Columns added later
(`bandwidth_mhz`, `detection`, `rat`, `gsm`) are added to older databases
automatically. GSM readings are left out of the learned EARFCNs.

```bash
sqlite3 vol/output/readings.sqlite "SELECT time, earfcn, pci, cgi, rsrp, lat, lon FROM readings"
```

## bladeRF usage

A bladeRF 2.0 micro (AD9361, 12-bit, up to 61.44 MSPS, 47 MHz–6 GHz) goes
through srsRAN's native plugin, built against libbladeRF 2.6.0 in the image:

```bash
./sib-scan.sh -K "$(grep -o '^[0-9]*' helpers/earfcns/portugal.txt)" -p auto -d bladeRF -g 30 -G 40 -t 45
```

- **MIB/SIBs are decoded by `lte_sib_decoder`**, not srsue (decision 48): the
  bladeRF is opened once per scan (~8 s) and each carrier takes ~1-3 s. `-U`
  goes back to srsue; srsue's `-t`/`-T` do not apply to the decoder.
- **20 MHz cells are decoded** (30.72 MSPS), so no `-W` list: in the web app,
  choose device *bladeRF* (device args empty) and the known-EARFCN preset
  sends 20 MHz carriers to srsue too.
- **Clock**: factory-calibrated VCTCXO, measured at ~1 ppm (0.8 kHz at 796 MHz,
  2.5 kHz at 2.6 GHz), within srsRAN's tolerance. `-p auto` still works.
- **Gain**: much lower than a HackRF's; 30 on B20/B8 and 40 on B3/B1/B7 worked
  where the signal is strong, 40 already saturated on B20 there (MIB SNR 1.9 dB
  at 40, 11.9 dB at 30).
- **Antenna on RX1**: srsRAN and the checks use channel RX1; TX1 and TX2 can
  stay unconnected (the TX module is never enabled). **A second antenna on
  RX2** is used by `lte_sib_decoder` with `sib-scan.sh -A 2` (web app: *RX
  antennas* 2, the bladeRF default): both channels are combined (decision 55).
  srsue, the PSS/SSS checks and 2G still use RX1 only. A 1.4 GHz antenna
  there gave much weaker B3/B7 detections than a wideband one. A Cisco
  4G-LTE-ANTM-D (LTE dipole, 698–960 / 1710–2690 MHz) gave +17.6 dB on B20 and
  +2.9 dB on B8 over the generic telescopic antenna, and about the same on
  B3/B7 — with it, use gain **15** below 1 GHz (30 saturated B20: MIB SNR
  1.6 dB at 30, 12.5 dB at 15) and 40 above.
- The PSS/SSS checks capture with `bladeRF-cli`, which must switch the AGC off
  before a manual gain is accepted.
- **Fixed 30.72 MSPS** (`-r 30.72e6`, the default with `-d bladeRF`): changing
  the AD9361's sample rate is slow (see decision 39), so the hardware stays at
  30.72 MSPS and srsue decimates in software. 15 MHz cells (23.04 MSPS, not an
  integer divisor) would fail; none is on the Portuguese list.
- **Sweep mode (`-S`) without a list** (decision 49): the band is captured in
  ~23 MHz pieces at 30.72 MSPS (2 s each) and `lte_sib_decoder` searches every
  EARFCN of each capture and decodes the cells from the same samples. In the
  web app choose *Sweep* with the bladeRF (e.g. the "Portugal sweep" preset):
  ~4 min for B20, B8, B28, B3, B1, B7; the known-EARFCN preset is faster
  (~1.5 min) when the carriers are known.
- **Use `-t 45`**: srsue takes ~10 s longer to start on a bladeRF, and with
  `-t 30` some cells that decode fine by hand (B3 1875, B7 2800) ran out of
  time in a full run.

Measured (known-EARFCN list, 21 EARFCNs, `-g 30 -G 40 -t 30`, strong-signal
site): 5:45 in total; 14 EARFCNs had a cell and **11 were fully decoded,
including six 20 MHz cells** (B3 1815/1835, B1 2120.3/2140/2160, B7 2640),
which a HackRF can only record as detected. The RSRP a bladeRF reports is not
calibrated to the HackRF's: compare values within one SDR only.

## Gain and antennas

The web app's SDR defaults (and the values in this README) were measured with a
**Cisco 4G-LTE-ANTM-D** LTE dipole on the SDR's RX input, at a site with strong
signals. **Another antenna, another place or another SDR unit needs other
values**: gain is the setting that most often decides whether a cell decodes.

Measured so far:

| SDR | Antenna, place | srsue gain < 1 GHz / ≥ 1 GHz | PSS/SSS capture gain | `-t` |
|---|---|---|---|---|
| HackRF One | stock telescopic, home (weaker signals) | 56 / 70 | 32,20 (default) | 30 |
| HackRF One | Cisco 4G-LTE-ANTM-D, work (strong) | 44 / 56 | 24,16 below 1 GHz | 30 |
| bladeRF 2.0 micro | generic wideband, work | 30 / 40 | 30 | 45 |
| bladeRF 2.0 micro | Cisco 4G-LTE-ANTM-D, work | 15 / 40 | same as srsue gain | 45 |

Signs that the gain is wrong:

- **Too high** (strong signal saturates the ADC or overloads the front end):
  cells are found but the MIB decodes with a low SNR (e.g. `snr=1.6 dB` in
  srsue's log) and SIBs rarely follow; PSS/SSS scores drop on the strongest
  carriers (a HackRF at 32,20 gave SSS 0.12 on B20 with the Cisco antenna);
  with a bladeRF, `bladeRF-cli` captures near full scale (±2048). Lower bands
  usually saturate first: a good antenna adds more there (+17.6 dB on B20 for
  the Cisco over the stock antenna, about the same on B3/B7).
- **Too low**: no cell found or PSS peaks near 1–2 (noise), weak cells missing.

How to find the values for a new setup (inside the container):

```bash
# PSS/SSS on a few known EARFCNs, one low and one high band at a time
python3 scripts/check_earfcns.py -v --sdr bladerf --gain 20 -e "6200 3625"
python3 scripts/check_earfcns.py -v --sdr hackrf -l 24 -g 16 -e "6200 3625"
# srsue on one cell: look at "MIB decoded ... snr=" and the number of SIs
DEV=bladeRF ARGS= SECS=25 helpers/srsue-debug.sh 6200 15
helpers/srsue-debug.sh 6200 44 --rf.freq_offset 16000     # HackRF: pass its clock offset
```

Aim for an MIB SNR of roughly 8 dB or more and all SIBs within ~15 s, then
put the values in the web app's form (or edit `SDR_DEFAULTS` in
`vol/webapp/static/app.js` to make them the defaults).

### Driving: checklist (bladeRF in a VM)

Measured on 2026-10-07 (VM, bladeRF, Portugal preset + "Also 2G" + Repeat):
~72 s per run (LTE ~58 s, 16 cells; 2G ~12 s, ~32 cells, ~28 with CGI), ~50
runs per hour, one open of the board, daemon memory flat at ~430 MB.

- Web app: SDR *bladeRF*, preset *Portugal (known EARFCNs, fast)*, tick *Also
  2G* and *Repeat until Stop*. With 2G the bladeRF runs with **one antenna
  (RX1)**: two antennas (245 MB/s) lose samples and most 2G cells come
  without CGI (decision 59). Keep the sample rate at 30.72 MSPS.
- USB: the bladeRF on a port of its own (USB 3, no hub shared with the GPS);
  the GPS puck on a USB 2 extension away from it (decision 57, GPS section).
- Before leaving: `sudo dmesg -w --time-format iso | grep --line-buffered -E
  "usb 4-|xhci" >> vol/output/usb-events.log` in a terminal of the VM (to see
  resets and drops afterwards); check *Location* shows the GPS source.
- If the board stops answering the run reopens it by itself (up to 2 times
  per run, 3 runs in a row); only then it stops with "SDR lost". After a USB
  disconnect (`lsusb` no longer lists it) re-attach it in UTM and start the run
  again; the daemon closes the SDR 10 min after the last run
  (`kill $(cat /tmp/lte_decoder.pid)` inside the container to do it now).
- Afterwards: `vol/output/usb-events.log` (resets, disconnects) against the
  scans table (`/api/scans`: duration and readings per step).

## LimeSDR usage

For LimeSDR devices use `-d soapy` to avoid a long search for UHD devices:
```bash
./sib-scan.sh -d soapy -a "rxant=LNAW" -b 3
```

## USRP clones

Place the custom firmware in `vol/helpers/uhd_images/` with the name UHD
expects, such as `usrp_b210_fpga.bin`. It is copied to
`/usr/share/uhd/images/` when the container starts. Useful for USRP B210
clones such as LibreSDR.

## Reading the results

```bash
cd /vol
python3 dbparsers/list-cells.py -d ./output/cells.sqlite   # band, EARFCN, RSRP, decoded SIBs
```
![cell basic info](./doc/1.png)

```bash
python3 dbparsers/get-info.py -d ./output/cells.sqlite     # SIB3/SIB5 info per EARFCN
```
![cell basic info](./doc/2.png)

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
| `vol/webapp/server.py` | the web app (`--port`, `--db` readings database, `--learned` learned-EARFCN file) |
| `vol/scripts/gsm_scan.py [--sdr hackrf] [--bands 900 1800]` | 2G scan: GSM-900/DCS-1800 cells into the readings database (see [2G (GSM)](#2g-gsm)) |
| `vol/scripts/gsm_decode.py <file.iq> -f <Hz> -r <rate>` | decode every GSM BCCH in a capture file (library used by `gsm_scan.py`; numpy version of `gsm_decoder`) |
| `gsm_decoder -i <file.iq> -f <Hz> -r <rate> -a "<arfcns>"` | (in the image) the GSM decoder in C++: one JSON line per cell, SI messages as hex |
| `vol/scripts/wide_chunks.py -b <band>` | split a band into the wide captures used by `sib-scan.sh -S` with a bladeRF (centre and EARFCN range per capture) |
| `vol/scripts/check_earfcns.py -e "<earfcns>"` | check EARFCNs for cells with PSS/SSS, measure the clock (`-p auto`) |
| `vol/webapp/demo/make_demo_db.py <db>` | readings database with fictitious data (test PLMN 001-01), for demos and screenshots |

## Changes and design decisions

Changes in this fork, newest last, with the reason for each.

1. **Receive-only srsue** (`worker/rx_only.patch`). `sib_logger.patch` does
   not disable TX, and srsue tried to connect (RRC connection request, PRACH).
   `radio::tx`, `tx_end`, `set_tx_freq` and `set_tx_gain` are now no-ops.
   Required anyway for SDRs with a single local oscillator (HackRF): SoapyHackRF
   applies `set_tx_freq` to the shared LO, so srsue ended up listening on the
   uplink frequency and never saw a cell.
2. **HackRF and RTL-SDR soapy modules** added to the image.
3. **Clock correction in ppm** (`-p`). A HackRF was measured at ~20.5 ppm
   (+16 kHz at 796 MHz); srsRAN's PSS search tolerates only a few kHz. The
   correction is given in ppm, not Hz, so one value works on every band:
   sib-scan converts it to srsue's `--rf.freq_offset` per EARFCN, and
   `worker/cell_search_ppm.patch` adds `-p` to `cell_search`.
4. **Sweep mode instead of cell_search for HackRF** (`-S`). Even with the
   clock corrected, `cell_search` found a cell about 1 time in 5, on the wrong
   EARFCN and with a wrong ID: it samples at 1.92 MSPS, where the HackRF
   filters poorly, and restarts the stream on every EARFCN. `hackrf_sweep`
   covers a band in under a second: LTE carriers show up as blocks of standard
   width (edges found at half level between noise and the block's plateau,
   25 kHz bins, noise floor measured 5 MHz beyond the band edges).
5. **Exact EARFCN and PCI with PSS/SSS** (`lte_pss.py`, numpy added to the
   image). A block's centre is only known to ±100 kHz, while srsue needs the
   exact EARFCN. 40 ms of IQ are captured at 7.68 MSPS, filtered to 1.92 MSPS
   and correlated with the three PSS over frequency offsets of ±150 kHz. The
   PSS is a Zadoff-Chu sequence, which correlates almost as well at the true
   offset ±15/30 kHz (peaks within 1 % measured on B3), so each of those
   hypotheses is checked with the SSS, which only decodes at the true offset
   and also gives the PCI. Blocks without PSS/SSS (GSM, NR, noise) are dropped.
   Without numpy, sib-scan falls back to trying the 3 closest EARFCNs per
   carrier and skips the rest once a MIB is decoded.
6. **Automatic clock calibration** (`-p auto`, `calibrate_ppm.py`). The
   offset measured on a carrier is its raster error (a multiple of 100 kHz)
   plus the clock error; the combination with the smallest |ppm| is taken, and
   the median over up to 3 carriers is used. This is unambiguous while the
   clock error is below 50 kHz at that frequency (~60 ppm at 800 MHz, ~25 ppm
   at 1.9 GHz), hence the advice to calibrate on B20/B8.
7. **Merge spectral holes.** A lightly loaded cell only transmits reference
   and control signals on part of its band, and one 20 MHz B3 carrier showed
   up as several 5 MHz blocks. Blocks closer than 0.5 MHz (less than the guard
   between any two adjacent LTE carriers) are merged, and calibration prefers
   blocks whose width matches a standard LTE bandwidth.
8. **No busy wait in `parse_save_sib.py`.** It polled the srsue log at 100 %
   CPU, competing with srsue, which must process samples in real time. It now
   sleeps 50 ms when there is no new line.
9. **Idle timeout and early stop** (`-T`). `-T` used to add its seconds to a
   deadline for every decoded SIB, so a cell with 6 SIBs was listened to for
   30 + 6 × 30 s. The deadline is now "last new MIB/SIB + `-T`". Also, RSRP was
   never marked as received, so the "everything decoded" check never passed
   and every cell ran until the timeout. With both fixes a cell takes ~70 s
   instead of ~3 min, with the same SIBs decoded.
10. **`-r` no longer recommended for HackRF.** Forcing 15.36 MSPS made no
    difference once tuning was fixed, and it asserts on 20 MHz cells (30.72 MSPS
    is not an integer multiple).
11. **Repository hygiene**: `vol/output/cells.sqlite` is no longer tracked
    (scan results reveal where the scan was made); obsolete `version:` key
    removed from `docker-compose.yml`; `-d`/`-D` typo fixed in an example;
    Python `__pycache__/` ignored; `notes/` ignored (private working notes).
12. **`run.sh` no longer runs `xhost +`.** It disabled X server access control
    for every client (local and remote) until `xhost -`, only so a GUI in the
    container could open windows, which the scan never does. If a GUI is
    needed, `xhost +SI:localuser:root` grants access to the local root user only.
13. **Readings database** (`readings_db.py`, `-R`). `cells.sqlite` has one row
    per EARFCN (`UNIQUE`), so a scan elsewhere overwrote earlier results; a map of
    readings needs every reading. The new database keeps all of them with
    location, PCI, RSRP, the identity decoded from SIB1 (MCC, MNC, all PLMNs,
    TAC, ECI → eNB ID and cell ID, CGI) and every field of `cells.sqlite`.
    `cells.sqlite` is still written, so the `dbparsers` scripts keep working.
    Each run of `sib-scan.sh` is recorded in `scans`, registered before
    calibration or sweep so a scan stopped early is recorded too.
14. **PCI from srsue's standard output.** With `sib_logger.patch` the PHY log
    has no PCI at the default level; srsue prints `Found Cell: … PCI=n` on
    stdout, which used to go to `/dev/null`. It now goes to `/tmp/ue.out` and
    the PCI of the last cell found (the one srsue camps on) is saved when the
    MIB or SIB1 arrives; a later miss never erases a known PCI.
15. **Location from one source at a time**: gpsd with a fix, else the browser,
    which the user can override on the map (see [Location](#location)). A manual
    position is kept until the user switches back to the browser, so a poor
    Wi-Fi fix does not silently replace it.
16. **Web app with the Python standard library** and Server-Sent Events: no new
    dependency in the image; Leaflet and OpenStreetMap tiles are loaded by the
    browser. It runs in the same image as a compose service with host
    networking (to reach gpsd and listen on the host's loopback only).
    State-changing requests must be JSON with a `localhost` Host header.
17. **`init: true` in docker-compose.** Stopping a scan kills its process group;
    the orphaned srsue/hackrf processes stayed as zombies because PID 1 was the
    Python server. Docker's init now reaps them.
18. **srsue's FFTW plans kept in a volume** (`srsran-home` mounted at `/root`).
    A new container spends >15 s planning FFTs on its first srsue run, longer
    than the `-t` timeout, so the first EARFCN of every new container failed.
19. **Container shell with `docker compose run --rm worker`** documented as the
    default instead of `run.sh`.
20. **Several bands in one run** (web app). Implemented in the server as a list
    of `sib-scan.sh` runs rather than in the script, so each band keeps its own
    scan record and log. The ppm measured on the first band is reused: on high
    bands the raster/clock split is ambiguous (decision 6). A second gain for
    bands above 1 GHz, because B3 needed `-g 70` where B20 used 56.
21. **Overlapping bands** (`-x`). B28 (758–803 MHz) contains B20's 791–803 MHz:
    a test scan read a B20 cell again as B28 EARFCN 9590. Bands now run in the
    given order and later sweeps skip carriers already read (±0.25 MHz).
22. **Joined and separate spectrum blocks both tried** (sweep with PSS/SSS).
    Merging blocks closer than 0.5 MHz (decision 7) also merged two operators'
    adjacent 10 MHz B20 carriers into one fake 20 MHz block. With PSS/SSS
    available, both the joined and the separate blocks are tested, and only
    those with LTE sync at their centre are kept.
23. **Lock needs a strong SSS or two agreeing captures.** A single capture gave
    a false lock with SSS 0.42 between two carriers, while real B20 cells score
    only 0.3–0.6 (strong neighbours fill the 8-bit range; more gain made it
    worse, so the capture gain stays fixed). A lock is accepted at SSS ≥ 0.6, or
    when two captures both reach 0.25 at the same CFO (±2 kHz): a false lock
    lands at a random CFO in ±150 kHz, so two agree by chance ~1 % of the time.
    The PCI may differ between the two, as several sectors share a carrier.
24. **systemd unit around `docker compose up`** instead of a Docker restart
    policy: it starts after `docker.service`, logs to the journal, and can be
    stopped/disabled like any service. `--no-build`, because building srsRAN at
    boot would take many minutes; the install script refuses to install
    without the image.
25. **Web page fits a phone screen**: the page never scrolls sideways (the
    readings table scrolls inside its card), so a scan can be followed from a
    phone's browser.
26. **Faster PSS/SSS checks.** In a 13.8 min Portugal run, checking the
    sweep's spectrum blocks took ~4–5 min: ~30 blocks, 1–2 captures each, ~3 s
    of single-threaded CPU per capture. Now:
    - one 90 ms capture per block, split into two independent 40 ms looks
      (starting `hackrf_transfer` costs ~1 s, the signal only 40 ms);
    - each look is analysed in a process pool on all CPU cores while the SDR
      takes the next capture (the SDR itself stays sequential);
    - correlations are zero-padded to FFT sizes with only factors 2, 3 and 5:
      a 40 ms look gave 76928 = 2⁷ × 601 points, and the prime factor made each
      FFT ~7× slower;
    - the coarse offset search (121 offsets × 3 PSS) uses 20 ms; the fine search
      and the SSS check use all 40 ms.
    Measured: B3 sweep (19 blocks) 150 s → 32 s, B20 40 s → 15 s, same carriers,
    EARFCNs and PCIs.
27. **Stopwatch and theme** in the web app. The server reports when the run and
    the current band started and when the run finished; the page counts from
    those. The theme is stored in `localStorage` (a per-browser preference) and
    applied before the page paints.
28. **Carriers too wide for the SDR are recorded, not decoded** (`-S`, default;
    `-w` to disable). On a HackRF, srsue always failed on 20 MHz carriers
    (30.72 MSPS > 20 MSPS) after waiting the full `-t` timeout plus start-up,
    ~40 s each, ~1.5 min per Portugal run. Carriers whose sweep block is
    ≥ 16 MHz wide are now saved at once as `detection = 'pss'` readings with
    EARFCN, PCI (from PSS/SSS), estimated bandwidth and location. The limit is
    16 MHz, not 15 MHz-class widths, because a B8 block measured 14.7 MHz wide
    was decoded by srsue on the HackRF (its MIB later showed a 5 MHz cell: the
    sweep had joined it with a neighbouring signal). Every reading also gets
    `bandwidth_mhz` (exact from the MIB when decoded), shown as the web app's
    BW column; detected carriers count as already read for overlapping bands.
    Measured: B1 7 s instead of ~80 s.
29. **Known-EARFCN mode** (`-K`, preset "Portugal (known EARFCNs, fast)").
    In the timed Portugal sweep (7:18) most of the time outside srsue went to
    sweeping and checking spectrum blocks, and the sweep still missed carriers:
    a weak B3 carrier at 1815 MHz (EARFCN 1300) looked like fragments and was
    never found, and the B8 carrier at 942.5 MHz was missed in one run. Cells
    advertise their operator's other carriers in SIB5, which gives a list of
    exact EARFCNs; checking each with PSS/SSS found both carriers and took 64 s
    for 19 EARFCNs, calibration included. A full run with this preset took
    5:29 instead of 7:18. Running srsue directly on the list
    was rejected: an EARFCN without a cell costs the full `-t` timeout plus
    start-up (~40 s), and about half the list has no cell at any one place.
    The list is seeded from a file and grows from the readings database and
    from SIB5 during the run, because no list is complete (see
    [Known EARFCNs](#known-earfcns)). `-G` sets the gain for EARFCNs above
    1 GHz, as one run now mixes low and high bands.
30. **Learned EARFCNs kept in their own file.** The known list already grew
    from the readings database, but deleting the readings (done twice while
    testing) forgot every carrier found. `vol/output/earfcns_learned.json` keeps
    each EARFCN ever read or advertised, with dates, bandwidth and operators; it
    is outside git because regional carrier variants show where you have been.
    The web app shows it in the Known EARFCNs panel.
31. **Screenshot with fictitious data.** A screenshot of real use shows CGIs,
    PCIs, TACs and the user's position, which must not be published.
    `vol/webapp/demo/make_demo_db.py` builds a database with the 3GPP test
    network PLMN 001-01, made-up identities and positions around Praça do
    Comércio (Lisbon); the server's `--db`/`--learned` options serve it on
    another port. The screenshot was taken with headless Firefox
    (`firefox --headless --screenshot`); the `?view=` parameter exists so the
    map tiles load with the page instead of after it.
32. **EARFCN list cross-checked with community data.** The Portugal Towers
    spectrum page lists the carrier centres its users' phones measured, per
    operator and band. Converted to EARFCNs they matched the SIB5-derived list
    exactly for B20/B8/B3/B1/B7, which suggests that list is close to complete
    nationally for those bands; B28's two carriers (9359, 9468) were missing
    and were added even though they showed no LTE sync here (probably 5G NR),
    because checking an EARFCN costs ~2 s.
33. **Favicon and sortable table.** `vol/webapp/static/favicon.svg` (antenna
    mast with radio waves) is the tab icon and the header logo;
    `favicon.ico` (16–64 px, served at `/favicon.ico` as browsers expect) was
    made with `rsvg-convert` and ImageMagick, its 16 px image from the simpler
    `favicon-16.svg` because the full drawing blurs at that size. Sorting is
    done in the page (every reading is already there); on a first click, time,
    RSRP and SIBs sort descending (newest, strongest, most complete first),
    the other columns ascending.
34. **bladeRF 2.0 micro support.** The board (xA5, firmware v2.6.0, FPGA v0.16.0
    — the current Nuand release 2025.10) did not work with the Ubuntu 22.04 or
    Nuand PPA libbladeRF (2.4.1): srsue reported constant overruns and never
    found a cell. The image now builds libbladeRF 2.6.0 (tag 2025.10) from
    source. With it srsue found the cell and decoded the MIB but never the SIBs:
    the srsRAN plugin read `SC16_Q11_META` samples with
    `BLADERF_META_FLAG_RX_NOW` on every call, which dropped samples buffered
    between calls (e.g. 9380 of 15360 valid), and every overrun made srsue
    re-sync the SFN ("Detected overflow, trying to resync SFN"), so the cell
    was never camped long enough for SIB1. `worker/bladerf_rx.patch` reads RX
    as a continuous `SC16_Q11` stream and counts samples for the RX time (TX
    uses the same format, as libbladeRF requires, and never transmits). Result:
    SIB1 + all SIs on 10 MHz cells and on a 20 MHz B1 cell (PRB 100, 30.72 MSPS).
    The SoapyBladeRF path was tried as an alternative and found no cell.
35. **PSS/SSS checks with a bladeRF** (`lte_pss.configure`, `check_earfcns.py
    --sdr bladerf --gain`): captures with `bladeRF-cli` (AGC off, manual gain,
    SC16 Q11). The same 15 EARFCNs took 63 s and 14 had a cell (SSS 0.5–0.99),
    against ~9 with SSS 0.3–0.6 on the HackRF at another place.

36. **srsue retries for confirmed cells** (`-y`, default 1 with `-K`/`-S`).
    In two bladeRF runs of the known-EARFCN list, PSS/SSS found 14 and 15
    cells but srsue decoded 11 and 9: it failed on different cells each time
    (1700/1875/2800 in one run, 6200/3475/300/… in the other, some with SSS
    0.87), so the failures are random, not tied to a cell or band. A failed
    EARFCN is queued again for the end of the scan; success is judged from
    this scan's rows in `readings.sqlite`, since `cells.sqlite` keeps MIBs of
    earlier scans and made the old neighbour-skip check (which now uses the
    same test) count them too. Only confirmed cells are retried: in `-q` mode
    there is no confirmation and a retry could be a wasted `-t`.

37. **Browser position resent after a server restart.** The page only sends
    the browser's position when it moves 5 m or its accuracy changes, so after
    a server restart (e.g. `systemctl restart`) the server had no position and
    readings were saved without one until the user moved or reloaded the page.
    The page now resends its last position when the server reports none.

38. **bladeRF TX module never enabled.** srsRAN's plugin configured and enabled
    the TX module whenever it started receiving. No sample was ever sent
    (`rx_only.patch` stops every TX path in the radio), but an enabled
    transmitter with no load on its port contradicts "never transmits".
    `bladerf_rx.patch` now leaves TX unconfigured and disabled when RX starts;
    the only remaining enable is in the send path, which `rx_only.patch` makes
    unreachable.

39. **bladeRF at a fixed 30.72 MSPS.** Per cell, srsue searches at 1.92 MSPS
    and decodes at 15.36 or 30.72 MSPS. On a bladeRF 2.0 each change
    reconfigures the AD9361: measured with `bladeRF-cli`, 1.56 s to 1.92 MSPS,
    0.60 s to 15.36 MSPS, ~0.35 s per filter bandwidth, 4.1 s for a full
    1.92 → 15.36 cycle (near instant on a HackRF). The time between MIB and the
    first frame at the decoding rate was ~2.9 s, and when the cell was lost
    srsue paid the cycle again. With `--rf.srate 30.72e6` the hardware rate
    never changes and srsRAN's radio decimates in software (integer ratios for
    1.4/3/5/10/20 MHz cells). srsRAN's bladeRF plugin then failed ("Error
    receiving samples"): with 16x decimation the radio asks for up to 153600
    samples per read, more than its 122880-sample conversion buffer, so
    `bladerf_rx.patch` now reads in pieces. Measured: SIB1 9.2 s after start on
    a B20 cell (it had timed out or taken ~12–13 s), 10.6 s instead of 11.3 s
    on a 20 MHz B1 cell. The remaining ~9 s per cell before the search starts
    is srsue start-up (PHY init ~6.5 s), the same with a HackRF.

40. **Two SDRs in parallel: tried, slower on this laptop.** bladeRF (20 MHz and
    unknown-width EARFCNs) and HackRF (5/10 MHz EARFCNs), each with its own
    `sib-scan.sh -K ... -n` at the same time, took 7:40 with 11 of 13 cells
    decoded and 4 first-attempt failures, against 5:32 and 12 of 12 with the
    bladeRF alone. The bladeRF failed only while sharing the CPU: two real-time
    srsue instances (the bladeRF one at a fixed 30.72 MSPS) plus the parallel
    PSS/SSS checks on an 8-core laptop starve each other. What remains from the
    test: `sib-scan.sh` is safe to run as several instances (per-instance srsue
    log/stdout files; it waits for its own srsue, `pidof` also matched the other
    SDR's and killed it), `-n` now also stops the SIB5 follow-up in `-K` mode,
    and `LTE_HACKRF_LOW_GAIN=lna,vga` sets the HackRF capture gain below 1 GHz.
    With a Cisco 4G-LTE-ANTM-D, a HackRF needed capture gain 24/16 below 1 GHz
    (32/20 overloaded it: SSS 0.12) and srsue gain 44 below / 56 above.

41. **Per-SDR defaults in the web app.** The best settings differ a lot between
    the SDRs (gain 44/56 vs 15/40, `-t` 30 vs 45, a HackRF capture gain) and
    were easy to get wrong. The SDR selector fills them in with the values
    measured with a Cisco 4G-LTE-ANTM-D at a strong-signal site (with the
    HackRF's stock antenna, 56/70 had worked at home). The HackRF capture gain
    below 1 GHz reaches `sib-scan.sh` as `LTE_HACKRF_LOW_GAIN`; the server only
    accepts `lna,vga` numbers.

42. **Sweep mode only with a HackRF.** A web app scan with the SDR set to
    bladeRF but the mode left on *Sweep* ran `hackrf_sweep` and the clock
    calibration on the HackRF that was also plugged in (18.8 ppm), then srsue
    on the bladeRF (~1.2 ppm) with that correction, ~14 kHz off: no cell
    decoded, one garbled MIB. Now choosing the bladeRF in the web app disables
    *Sweep* and selects the known-EARFCN preset, the server rejects sweep with
    any SDR but a HackRF, and `sib-scan.sh -S` refuses other devices before it
    registers a scan or calibrates.

43. **Retry and time out on SIB1, not on the MIB.** A bladeRF run found 14
    cells in 8:26: 12 complete and two (20 MHz, B1 2120.3 and B7 2680) with a MIB
    but no SIB1, hence no CGI. Those two counted as decoded, so they were not
    retried, and each waited the full `-T` (30 s) after the MIB for a SIB1 that
    never came. Now the countdown after the MIB is 10 s until SIB1 arrives, a
    retry is decided on SIB1 (`has_mib.py --sib1`), and a retry completes the
    reading row of the first attempt instead of adding a second one.

44. **srsue's FFTW plans computed before the scan, without an SDR.** srsue
    plans its FFTs with `FFTW_MEASURE` at start-up and saves them
    (`~/.srsran_fftwisdom`) only when it exits, but `sib-scan.sh` stops it with
    `kill -9`. On an ARM64 VM (Ubuntu 26.04 under QEMU on a MacBook M4,
    bladeRF over USB 3 passthrough) planning took ~20 min, so srsue never got
    past "Waiting PHY to initialize" before the per-cell timeout, and every
    attempt started over.
    `vol/helpers/fftw-warmup.sh` runs srsue with the `file` RF device reading
    `/dev/zero` until the PHY is up, then stops it with SIGINT so it saves the
    plans; `sib-scan.sh` calls it once at the start (~1 s when the plans exist).
    srsue is still killed with `-9` per cell on real hardware (see 45): a
    SIGINT costs 5 s per cell ("Couldn't stop after 5s") and the plans made
    after the cell is found are quick. On the VM, with the plans saved, srsue found a B20 cell 25 s after
    start with the bladeRF and decoded SIB1 with 2 overflows per minute.

45. **srsue stopped with SIGINT inside a VM.** In the same VM, the bladeRF
    vanished from the guest ("USB Device [2cf0:5250] disconnected (fatal IO
    error)" in QEMU) right when `sib-scan.sh` killed srsue with `-9` while it
    was still searching for the cell (twice, at the `-t` timeout), and the
    retry failed with "Unable to open device". srsue stopped with SIGINT closes
    the SDR itself and the device stayed. `sib-scan.sh` now sends SIGINT and
    waits up to 15 s when `/sys/class/dmi/id/sys_vendor` names a hypervisor
    (QEMU, Parallels, VMware, VirtualBox); natively it keeps `kill -9`, which is
    ~5 s faster per cell.

46. **bladeRF at 15.36 MSPS on arm64.** In the same VM srsue found the B20 cell
    but kept losing it (16 "Found Cell" in 60 s) and SIB1 took 30-50 s or never
    came: its SYNC thread, which reads and decimates the fixed 30.72 MSPS, ran
    at 97% CPU. At 15.36 MSPS it ran at 57%, srsue kept the cell and a
    `sib-scan.sh -K` run decoded MIB and SIB1-5 in one attempt. Letting srsue
    change the rate itself found no cell in 50 s (see the bladeRF section).
    `sib-scan.sh` defaulted to `--rf.srate 15.36e6` for `-d bladeRF` on
    arm64, and the web app passed 20 MHz EARFCNs as `-W` there. Replaced by 47.

47. **bladeRF USB buffers of 32768 samples.** Profiling decision 46 with gdb
    showed the thread at 97% was not srsue's but libbladeRF's stream thread
    (it inherits the name SYNC), in `ioctl` submitting USB transfers. The
    plugin sized its RX buffers from the sample rate when the stream starts,
    1.92 MSPS, i.e. 1024 samples: ~30000 transfers per second at 30.72 MSPS,
    each an expensive call in a VM. On a 20 MHz B3 cell in the arm64 VM:

    | RX buffer (samples) | stream thread CPU | SIB1 after start | SI messages in 60 s |
    |---|---|---|---|
    | 1024 (old) | 96% | 44 s | 10 |
    | 4096 | 44% | 50 s | 12 |
    | 16384 | ~10% | 14 s | 25 |
    | 32768 | ~10% | 11 s | 59 |

    `bladerf_rx.patch` now configures 32768-sample buffers (32 buffers, 16
    transfers), and decision 46 is reverted: 30.72 MSPS again on every
    platform, 20 MHz cells decoded with srsue in the VM (a 10 MHz cell: SIB1
    after 12 s). Portugal preset in the VM afterwards: 13 cells, all 13 with
    SIB1 (5 of them 20 MHz), in 9:37; before the fix 6 of 13 in 15:06. The
    same small buffers were used natively and may explain
    part of the random srsue failures with a bladeRF there (decision 36).

48. **`lte_sib_decoder` instead of srsue (bladeRF).** srsue is a whole UE: ~9 s
    to start per cell (plus ~7 s to open a bladeRF), then it camps and collects
    SIBs at its own pace. `worker/sib_decoder/lte_sib_decoder.cc` uses
    libsrsran's PHY directly, as `pdsch_ue` does: PSS/SSS search and PBCH at
    1.92 MSPS, then `ue_sync` + `ue_dl` at the cell's rate with SI-RNTI in the
    subframes that can carry SIB1 and SI messages, ASN.1 decoding with srsRAN's
    RRC library. It writes the same `Content:`/`powermeasure`/`Found Cell` lines
    as srsue, so `parse_save_sib.py` and the databases are unchanged; a final
    `[decoder] done` line ends each carrier's log. `sib-scan.sh` runs it as a
    coprocess for the whole scan (`-s`: one "earfcn gain offset log" line per
    carrier), so the SDR is opened once; it is closed while `bladeRF-cli` does
    the PSS/SSS checks. Measured on the bladeRF in the arm64 VM:

    | | srsue | lte_sib_decoder |
    |---|---|---|
    | open the bladeRF | per cell (~7 s) | once per scan (8.3 s) |
    | one carrier, MIB to all SIBs | ~25-60 s | 0.4-3 s (up to ~10 s on weak cells) |
    | Portugal preset (web app) | 9:37, 13 cells with SIB1 | 2:32, 14 cells with SIB1; **1:18, 15 cells** without the pre-check |

    Details that mattered: candidates of the cell search are only accepted
    once their PBCH decodes (a false PSS/SSS hit at PSR ~3 otherwise blocked the
    carrier); srsue's receiver settings are needed (channel-estimator filter,
    CFO from the reference signals fed back to `ue_sync`, 8 turbo iterations:
    with the fields left at zero the SNR fell to ~1 dB within seconds); SI
    messages sent with DCI 1C carry no redundancy version and ue_dl applies
    SIB1's formula to them, so the four RVs are tried; a PBCH read every 32
    frames and a subframe-continuity check keep the SFN right after lost
    samples; `ue_sync` is reset when "subframe 0" carries no PBCH (a wrong SSS
    decision stays wrong while tracking). Readings get `detection = decoder`.
    Some cells also send SIB24 (NR neighbours), which srsue never reported;
    `parse_save_sib.py` used to crash on it (no such column in `cells.sqlite`)
    and lose the rest of the carrier's SIBs.
    Default with `-d bladeRF` (`-X` elsewhere, untested with a HackRF; `-U`
    for srsue). With `-K` and a bladeRF the PSS/SSS pre-check (`bladeRF-cli`
    captures, ~75 s of the 2:32) is skipped: the decoder's own search finds the
    cells (it found B1 2140, which the pre-check had missed), an empty EARFCN
    costs ~5 s, SIB5 neighbours go straight to the decoder, retries only happen
    where a MIB was decoded, and `-p auto` is the median of the cells' CFO in
    ppm (1.16, the pre-check had measured 1.07-1.17), recorded but not applied. Not yet: soft combining of SI retransmissions, which would help
    low-SNR cells (B8 3475 at ~4 dB often gives SIB1 only).

49. **Wide captures with the bladeRF: carriers found without a list.** With
    the decoder at ~1 s per carrier, decoding several known carriers from one
    capture saves little; what a capture wider than one carrier adds is looking
    at every EARFCN it covers, which gives the bladeRF a sweep mode (`-S`, until
    now HackRF-only). `lte_sib_decoder` got a capture source: 2 s of samples in
    RAM, and per EARFCN a frequency shift (NCO) before the usual decimation,
    with time counted in samples (offline decoding runs faster than real time:
    all SIBs of a carrier in 0.2-0.7 s). Commands in `-s` mode: `wide` (known
    carriers from one capture) and `scan` (capture, probe each EARFCN with
    PSS/SSS and two matching PBCH decodes, then decode the cells found; hits
    within 3 EARFCNs of a stronger one are aliases). `vol/scripts/wide_chunks.py`
    splits a band into captures with non-overlapping EARFCN ranges that fit in
    0.4 x the rate - 0.6 MHz each side of the centre; `-x` (MHz already read in
    an overlapping band, e.g. B20 inside B28) is honoured. The web app allows
    *Sweep* with the bladeRF again (decision 42 blocked it because it meant
    `hackrf_sweep`); a bladeRF sweep never touches a HackRF.
    Measured in the arm64 VM: ~150-230 EARFCNs probed in 3.5-4 s per capture;
    B20 (2 captures) 22 s including opening the bladeRF; the Portugal sweep
    preset (17 captures) 4:01, 16 carriers / 17 cells found (two on B1 2160),
    15 with SIB1 — every carrier of the known list, without it.
    What went wrong on the way: the first probes missed ~1 cell in 3 because
    each capture began with samples buffered before the retune (libbladeRF
    holds ~50 ms; now 200 ms are dropped); and a single PBCH decode was not
    enough: its 16-bit CRC, tried over 40 frames x 4 SFN offsets x 3 antenna
    counts, passed by chance about once per band ("PCI 0" hits).
    Later: the probe tries the PBCH of every PSS/SSS candidate in PSR order
    (B3 1500 holds two cells, and the stronger PSS was often the one whose
    PBCH failed: found in 3 of 4 captures instead of 1 of 3), and a cell the
    2 s capture leaves at MIB or SIB1 gets a live decode at the end of the
    band (up to 4 acquisitions, decision 50). With the decoder, retries only
    happen where a MIB was decoded: SIB5 neighbours without a cell here cost
    ~5 s once, not twice. Sweeps in a row: 16 and 15 carriers, 14 with SIB1.
    61.44 MSPS (49 MHz filter) also works over the VM's USB 3 and found all
    three 20 MHz carriers of B1 and of B3 in one capture each, but probing costs
    5-10x more per EARFCN (22-41 s per capture), so 30.72 MSPS is the default.

50. **Decoder on weak or interfered cells: new acquisitions and soft
    combining.** Detailed logs of the carriers that failed (B8 3475, B3 1875,
    B7 2800) showed two kinds of attempt: good ones with ~10 dB SNR and SIB1
    within ~0.2 s, and bad ones with 1-7 dB from the first subframe on and a
    PCFICH (CFI) that changed every subframe, i.e. a bad timing lock from the
    acquisition (probably another cell with the same PSS and other timing;
    srsue has the same 60-80 % per attempt). So the decoder now waits 1.5 s
    for SIB1 instead of 4 and acquires again, up to 4 times within 12 s per
    carrier, also when SI messages stall after SIB1; what was decoded is kept
    across acquisitions. It also soft-combines retransmissions like srsue's
    MAC: SIB1's four transmissions per 80 ms and an SI message's
    retransmissions within its SI window (computed from SIB1's
    si-WindowLength, periodicities and order), with the 36.321 redundancy
    versions; the four RVs on their own remain as a fallback. On six hard
    carriers, three rounds: 15 of 18 complete (before: most rounds had several
    carriers with MIB or SIB1 only). Portugal known-EARFCN preset: 1:22, 16
    cells, 15 with SIB1 and 14 with every SIB (B7 2950 gives only the MIB).

51. **2G (GSM) with a numpy decoder on wide captures** (`gsm_scan.py`,
    `gsm_decode.py`). gr-gsm is not packaged for Ubuntu 22.04 and would pull
    GNU Radio into the image, and gr-osmosdr links the distribution's
    libbladeRF 2.4.1, which does not work with this board (decision 34). So
    the decoder is written from the specifications (3GPP 45.002/45.003/44.018)
    in Python with numpy, and captures come from `bladeRF-cli` /
    `hackrf_transfer` like the PSS/SSS checks. Chain per capture:
    - **Filter bank**: overlap-save FFT (1/8 overlap), each 200 kHz channel
      filtered (flat to 80 kHz, cosine to 130 kHz) and resampled exactly to
      2 samples per symbol (block sizes with B/M = rate/541.67 kHz). Blocks of
      ~86 k samples: the first version used 2.7 M and its FFTs did not fit in
      the CPU cache (8 processes were no faster than 2).
    - **FCCH**: the tone at +67.7 kHz, found with a differential detector
      (insensitive to a small frequency error; a coherent one lost the tone at
      1 kHz error). GMSK data also gives coherence ~0.7 at phase -45°, so only
      the real part counts (threshold 0.85). LTE carriers still give tone-like
      hits, so hits count only when another one is 10, 11, 20, 21 … 51 frames
      away (FCCH frames of the 51-multiframe), and at least 40 % of them must.
      A 0.4 s look at every channel picks the ones worth channelising in full
      (~50 of 174 on GSM-900).
    - **Frequency error** from the FFT peak of the tone around each FCCH (the
      phase of w[n]w*[n-1] was biased by GMSK samples in the window: −4 to −13
      kHz instead of +1 kHz on weak channels, which broke everything after).
    - **SCH**: BSIC and frame number; two SCH must agree (same BSIC, frame
      numbers matching the time between them): its 10-bit parity alone passed
      by chance on LTE carriers.
    - **BCCH** on frames 2–5 of every 51-multiframe: least-squares channel
      estimate on the training sequence (5 taps, all timing offsets at once),
      max-log BCJR equaliser (soft bits, batched over all bursts of a
      channel), deinterleaving, soft Viterbi (K=5) and the Fire code check.
    Captures: 1.2 s (0.8 s: 17 cells with CI, 1.2 s and 1.6/2 s: 25), at 56
    MSPS so GSM-900 fits in one (2 s at 40 MSPS, 38 MHz filter: 20 cells; at
    56 MSPS: 28).
    The next capture is recorded while the previous one is decoded; once a
    `bladeRF-cli` capture started during a decode stopped after a few ms and
    never returned, so a capture that takes 15 s longer than it should is
    recorded again. Speed on the i7-8550U (GSM-900 capture): first version
    88 s, parallel channels 21 s, then cache-sized blocks, FCCH look-ahead and
    batched equaliser ~11 s. GSM readings reuse the LTE columns (ARFCN in
    `earfcn`, BSIC in `pci`, LAC in `tac`, CI in `cell_id`) with `rat = 'GSM'`,
    so the web app's table, map and filters work unchanged; the learned-EARFCN
    list and `-x` skip them. The GSM step runs after the LTE ones in the web
    app so that a HackRF's measured clock error can be passed on. Measured:
    Portugal known-EARFCN preset + 2G with the bladeRF, 2:22 in total (LTE 16
    cells in 1:53, GSM 33 cells, 23 with CGI, in 29 s).

52. **2G in ~10 s: the decoder in C++ and one capture session.** Timing the
    29 s scan: ~3.4 s for the first capture, then decoding (11 s GSM-900,
    ~7 and ~5 s DCS-1800, 2.8 s of each being the FCCH look-ahead), with the
    later captures hidden behind it. `worker/sib_decoder/gsm_decoder.cc` is
    the same chain as `gsm_decode.py` in C++ (FFTW single precision, threads
    over blocks and over channels); on the same GSM-900 capture it found 21
    cells against 22 (one weak cell on the edge), same BSICs and SI3s, in
    3.9 s instead of 10.6 s, then 2.3 s after removing a sin/cos per sample
    (phase by recurrence), two modulos per gathered bin (and the bins outside
    the filter) and the single-threaded zeroing of ~300 MB of channel
    buffers. It prints the SI messages as hex; Python parses them, so there
    is one parser. With decoding that fast, opening the bladeRF (~2 s per
    `bladeRF-cli`) dominated: the three captures now run in one session and
    a file counts as complete when it has its full size (6.1 s for all three
    instead of ~10 s). Result: ~10 s for both bands (4 runs: 25–30 cells,
    23–24 with CGI). Also fixed on the way: the multiprocessing pool stops
    its workers with SIGTERM and they inherited `gsm_scan.py`'s cleanup
    handler, which deleted the captures (a run ended with "No such file");
    and the numpy version put its buffers in `/dev/shm` without checking the
    space (Docker's default is 64 MB), which hung the pool.

53. **Known-EARFCN preset + 2G from 1:33 to ~1:04.** Timing a run: 8 s
    opening the bladeRF, ~25 s on five EARFCNs without a cell (5 s of search
    each), ~15 s on a weak cell that the decoder acquired 4 times and
    `sib-scan.sh` then retried 4 times more, ~13 s on a cell whose SI
    messages stalled after SIB1 (6 s wait after each new SIB), ~18 s decoding
    the rest, ~8 s for 2G. Changes: the decoder's search + MIB limit is 2 s
    (cells show up within ~1 s); it waits for a missing SI message 3
    periods of the slowest one still missing (from SIB1's schedule, capped at
    `-T`, 6 s) instead of 6 s; and with the decoder `sib-scan.sh` does not
    retry a carrier (cells of a wide capture still get their live decode).
    Two runs: 1:04 and 1:03, 15 and 16 LTE cells all with SIB1 and SIB2/3
    (before: 1:33, 16 cells, 15 with SIB1), plus 25-28 GSM cells. A weak cell
    (B8 3525, -78 dBm) can now be missed by the shorter search.

54. **Co-channel sectors: blind CFI and one PCI per reading.** A B8 cell with
    RSRP -57 dBm gave no SIB1: the PSS was strong (PSR 8-10) but the SNR stayed
    at 2-5 dB and the PCFICH gave a different CFI almost every subframe. The
    carrier holds two sectors of one eNB (PCIs 3n and 3n+2) and the spot was
    between them: good RSRP, poor SINR. When no SI-RNTI DCI is found with the
    decoded CFI, the decoder now tries the other two (the PDSCH's 24-bit CRC
    guards the result). That test also showed that a new acquisition could
    lock onto the other sector and add its SIBs to the first one's reading: a
    reading now keeps one PCI once its SIB1 is in (before that, the decoder
    moves on to the new cell), and the RSRP line is written after SIB1 (or at
    the end), so it is the kept cell's. Search + MIB went back to 3 s (2 s
    once missed a strong cell). That cell: SIB1 in 8 of 8 attempts (every SIB
    in 6), none before; known preset + 2G: 1:09 and 1:07, the cell with CGI
    both times.

55. **Two receive antennas on the bladeRF (RX1 + RX2).** Where two sectors of
    one site overlap on a carrier, RSRP is high but the SINR is 2-5 dB and the
    decoder needs re-acquisitions or fails. The bladeRF has a second receive
    channel: `bladerf_rx.patch` now opens RX1+RX2 when asked for 2 channels
    (`BLADERF_RX_X2`, interleaved samples split per channel on read, gain on
    both, shared LO and rate), and `lte_sib_decoder -A 2` passes both to the
    cell search, PBCH, `ue_sync` and `ue_dl`, which combine them; captures
    keep one buffer per channel. A/B with two identical antennas, 3 rounds:
    B8 3475 (sector overlap) + B3 1875, every SIB in 9 of 9 decodes with 2
    antennas against 6 of 9 with 1, and 11-15 s against 21-26 s (fewer
    re-acquisitions). It does not help against a co-channel interferer: on
    B20 6400 one sector (PCI 65) gets its SIB1 DCI in every subframe but no
    PDSCH ever decodes, with 1 or 2 antennas (probably the other sector's
    SIB1 on the same resources; combining adds signal, it does not cancel
    interference); the other sector (63) decodes and fills the reading. Known
    preset + 2G with 2 antennas: 1:08 and 0:58, 15 and 16 of 16 cells with
    SIB1 (1 antenna: 1:09 and 1:07, 14 of 16 and 15 of 15).

56. **Warning when the image is older than the scripts.** A run on the x86
    PC took 10:49 instead of ~1:30: after `git pull` brought the RX1 + RX2
    change, `sib-scan.sh` passed `-A` to an `lte_sib_decoder` built before it,
    which refused to start, and every cell fell back to srsue. `sib-scan.sh`
    now checks that the decoder knows `-A` and otherwise says to rebuild the
    image; "Build and run" says to rebuild after a pull.

56. **gpsd: last fix up to 30 s old, without waiting.** With the phone's GPS
    relayed over Wi-Fi (GPSd Forwarder → Mac → VM), the stream stops for
    seconds, sometimes minutes. `location.from_gpsd` used to wait up to 2 s for
    the next fix: with gpsd running but no GPS, every reading paid it, and a
    known preset + 2G run took 1:48 instead of ~1:05. It now asks gpsd for its
    last fix (`?POLL`, answered in ~2 ms) and uses it if it is at most 30 s old
    (`MAX_FIX_AGE_S`); the web app's fallback to the browser position waits
    30 s too (`GPS_STALE_S`, was 5 s). Short gaps keep the GPS position; the
    fix time is stored with the reading, so its age is visible.

57. **Stop when the SDR stops answering.** In a VM with the bladeRF and a GPS
    puck on the same USB-C hub of the host, the bladeRF dropped off the bus
    mid-run (`NIOS II ... timed out`, then `fatal IO error`); the rest of the
    run, and every "Repeat until Stop" run after it, spent minutes timing out
    on each carrier. With `lte_sib_decoder`, `sib-scan.sh` now exits with code
    3 after 3 carriers in a row that showed USB errors and gave no MIB, and
    `gsm_scan.py` exits with 3 when a capture fails. The web app treats 3 as
    "SDR lost": it skips the remaining steps (e.g. 2G) and does not repeat.
    A bus-powered bladeRF needs a port (or a powered hub) of its own: the
    bladeRF 2.0 micro draws up to ~900 mA, and a second device on the same
    port can brown it out when it tunes above ~1 GHz at high gain.
    In a VM (UTM/QEMU) the bladeRF can also drop off the virtual USB bus even
    on its own port: `gsm_scan.py` now stops its `bladeRF-cli` with SIGINT
    (kill -9 only after 8 s) because killing it makes QEMU lose the device.
    If it still happens after a run, disable USB autosuspend in the VM
    (`usbcore.autosuspend=-1`) and check `sudo dmesg` for the `xhci` message.
    Analysis of a drop (2026-10-07, `dmesg` against the `scans` table, VM
    clock vs UTC): every `usb 4-3: reset SuperSpeed USB device` fell on the
    exact second a process opened or closed the bladeRF (end of
    `lte_sib_decoder`, start of `gsm_scan.py`, ...), and after 2-5 such resets
    the device disconnected (`USB disconnect`), the last time right as the
    final LTE step ended. Nothing else on the bus was involved (the u-blox GPS
    is on another controller). The bladeRF is already on `qemu-xhci`
    (`usb3`/`usb4` are PCI 00:05.0; the NEC xHCI, 00:04.0, only has the
    keyboard/mouse/tablet), passed through by UTM's SPICE `usb-redir`, so
    changing the controller will not help; the resets come from usbredir.
    The web app now waits
    `STEP_GAP_S` (2 s) between steps, to cut the open/close churn; whether
    that is enough is still to be confirmed over several Runs.
    Second drop, same day, with the 2 s pause in place: 4 resets, then the
    disconnect at the `gsm_scan.py` -> LTE hand-over (the first drop was at
    the LTE -> `gsm_scan.py` one), and the next LTE step then ran 37 s with
    0 readings. So the pause is not enough: both drops hit a change between
    `gsm_scan.py`'s `bladeRF-cli` and `lte_sib_decoder`.
    Measured with `dmesg -w` timestamps against the web app's step starts
    (4 drops, 2026-10-07): every reset and every disconnect falls on the
    second a new process starts and opens the bladeRF (`sib-scan.sh`,
    `gsm_scan.py`); none happens while a process is running or when it closes
    the device. Roughly 1 open in 4 ends in a disconnect (last one: the first
    open after the replug survived, the second, the 2G step 3 s after the LTE
    step, did not). A Run opens the bladeRF twice with "Also 2G", so fewer
    opens per hour is the way out (one process holding the SDR for several
    steps/Runs), not longer pauses.

58. **`-K` with the bladeRF: known EARFCNs from wide captures.** Decision 49
    left `-K` decoding one carrier at a time (retune, ~3 s search, SIB wait:
    ~73 s for the 22 EARFCNs of the Portugal preset). With the decoder's
    `wide` command, `sib-scan.sh -K` now groups the list with
    `scripts/known_chunks.py` into captures of up to ~23 MHz (same usable
    width as `wide_chunks.py`; groups never straddle 1 GHz because the gain
    differs), captures 2 s per group and decodes every carrier from RAM: the
    Portugal list is 10 captures. EARFCNs the capture could not read (`error`)
    are decoded live; cells left at the MIB or SIB1 get a live decode at the
    end (as in decision 49); a carrier with no cell (`nocell`) is not retried.
    3 groups in a row with no readable carrier exit with code 3 (SDR lost).
    Measured (VM, bladeRF, Portugal preset, 22 EARFCNs): the captures
    themselves take ~38 s for the 10 groups (2.2 s each plus decoding), but
    only 5 of 14 cells came out with all SIBs; the other 9 stopped at the MIB
    or SIB1 (a 2 s capture allows one timing lock, and SIBs with long periods
    do not fit) and went to the live decode at the end, ~6 s each. Two runs:
    1:06 and 1:32, against 1:02-1:17 one carrier at a time, same 15 cells. No
    gain, so it is **off by default**: `-Z` enables it. The live decoder
    already is the fast path; the time is the SI wait, not the retune.

59. **Persistent decoder: the bladeRF is opened once, not once per step.**
    Decision 57's measurements: every USB reset/disconnect of the bladeRF in
    the VM falls on a process opening the board. `sib-scan.sh -P` (the web
    app passes it for the bladeRF) starts `lte_sib_decoder -s -D /tmp/lte_decoder`
    in its own session instead of as a child: commands go in through
    `/tmp/lte_decoder.in`, answers come out of `.out` (FIFOs opened read/write
    by the daemon, so clients come and go), `.pid` and `.cfg` (antennas,
    device, rate) say whether the running one can be reused; with other
    settings it is restarted. Each client sends `hello` first and discards
    everything up to the answer, so lines left by an interrupted client never
    reach the next. The decoder closes the SDR after 10 min without a command
    (`-I`), and `sib-scan.sh` kills it when the SDR stops answering (a replug
    needs a fresh open). While it is open, nothing else can use the board
    (`bladeRF-cli`, the old 2G path): wait 10 min or `kill $(cat /tmp/lte_decoder.pid)`.
    2G goes through it too: `gsm_scan.py --sdr bladerf` detects the daemon
    and uses its new `rec <file> <hz> <s> <gain>` command (captures written
    as int16 I/Q like `bladeRF-cli`, so `gsm_decoder` is unchanged). The
    daemon runs at its fixed 30.72 MSPS (23 MHz usable), so GSM-900 takes 2
    captures and DCS-1800 4 instead of 1 and 2 at 56 MSPS: ~3 s more of
    capture, against ~2 s saved by not opening `bladeRF-cli`, and no extra
    opens. Without a daemon `gsm_scan.py` behaves as before. A Run with
    "Also 2G" now opens the bladeRF once per 10 minutes of activity instead
    of twice per Run. Tested with the `file` RF device and a protocol stub
    only; **not yet with the real bladeRF**: compare the Run time and the
    cells found with decision 53/54's numbers, and count the resets in
    `usb-events.log`.

    First real test (2026-10-07, VM, "Also 2G" + Repeat): **31 runs in 45
    minutes with a single open** (one reset in `usb-events.log`, no
    disconnect), median 69 s LTE (16 cells) + 13 s 2G (30 cells; 8 s before,
    the extra captures at 30.72 MSPS). Then the board stayed on the USB bus
    but stopped answering (libbladeRF "Transfer timed out", "NIOS II ...
    timed out", "Read/Write Error -5", no xhci message): three carriers came
    back `nocell`, the 2G capture failed, exit 3, repeat stopped. Two gaps:
    the daemon's stderr went to its log file, so `sib-scan.sh` never saw the
    USB errors (now `dup2`'d to the FIFO, as the old coprocess had it with
    `2>&1`), and exit 3 ended the repeat for good. Now, after 3 carriers with
    USB errors and no MIB, `sib-scan.sh -P` closes and reopens the SDR (2
    times, those carriers are queued again) and the web app opens it again
    in the next run after 10 s (3 runs in a row with exit 3 before it gives
    up). Whether a reopen revives a board in that state is not known yet.

60. **Project renamed to CellCensus** (2026-11-13). The tool no longer reads
    only LTE (GSM since decision 22/2G), so "LTE SIB parser" was wrong. What
    changed, and what did not:
    - Web app: title, header and CSV export name (`cellcensus_*.csv`). The
      favicon/logo is a generic cell mast with no text, so it stays.
    - Docker: image `cellcensus-worker` (was `lte-sib-parser-worker`);
      `docker-compose.yml` now sets `name: cellcensus`, so containers and the
      FFTW volume are `cellcensus_*` whatever the checkout folder is called
      (the volume was `<folder>_srsran-home`, i.e. it silently changed with a
      folder rename and a fresh volume costs ~20 min of planning on ARM64).
    - systemd: unit `cellcensus-webapp.service`; `install-service.sh` removes
      the old `lte-sib-parser-webapp.service` and its container (they hold
      port 8080).
    - Not renamed: `sib-scan.sh`, `lte_sib_decoder`, `sib_logger.patch` and
      the scripts, which describe components, not the project; code comments in
      the patches; the `upstream` remote and the credit links to
      [godfuzz3r/lte-sib-parser](https://github.com/godfuzz3r/lte-sib-parser),
      which is somebody else's repository and keeps its name.
    - Migrating an existing install: `docker tag lte-sib-parser-worker
      cellcensus-worker` (or rebuild), copy the old volume if it has plans
      (`docker volume create cellcensus_srsran-home`, then `cp -a` between the
      two volumes in a throw-away container), `sudo systemd/install-service.sh`.
      After renaming the GitHub repository: `git remote set-url origin
      https://github.com/oicnanev/cellcensus.git` (the old URL redirects).

61. **`sib-scan.sh -d bladeRF` aborts when the board is not on the USB bus**
    (2026-11-13). After a reboot the bladeRF did not enumerate (it was gone
    from the host's `lsusb`), and a web app run still started: the decoder
    could not open the board, `sib-scan.sh` fell back to srsue, which could
    not either, and `parse_save_sib.py` waited the full `-t 45` s for a MIB on
    every EARFCN (the 23-EARFCN preset would have taken ~17 min instead of
    ~70 s, and produced nothing). Now, before registering the scan, the script
    looks for USB vendor `2cf0` (Nuand) in `/sys/bus/usb/devices/*/idVendor`,
    prints what to do and exits with code 3, the "SDR lost" code the web app
    already handles (a repeating run retries a few times, then gives up).
    sysfs and not `bladeRF-cli -p`/libbladeRF: they open the board, which is
    what makes a bladeRF drop off a VM's USB bus (decision 59). It only tells
    "present on the bus": a board that is there but stuck (libusb timeouts) is
    still handled by the USB-error logic of decision 59. Compose mounts
    `/dev/bus` with `devices:`, i.e. copies the device nodes when the
    container starts, so a board plugged in after that is not visible inside
    until `sudo systemctl restart cellcensus-webapp`; the message says so.

62. **The decoder's FFT plans are saved and pre-computed** (2026-11-13). After a
    reboot a web app run took 6:26 instead of ~1:20. The log showed it: the
    first carrier of each bandwidth took 70-90 s (EARFCN 6200, 10 MHz: 93 s;
    3475, 5 MHz: 69 s), the next ones of the same bandwidth 0.5 s. srsRAN
    computes FFTW plans with `FFTW_MEASURE` (very slow on ARM64) and writes
    them to `~/.srsran_fftwisdom` when the process exits; `lte_sib_decoder`
    never kept them, for two reasons found by experiment:
    - srsRAN does not read the file into a process that has planned nothing, so
      any short-lived `lte_sib_decoder` overwrote the saved plans with an
      empty set when it exited. `sib-scan.sh` runs `lte_sib_decoder -h` twice
      at start (is the decoder new enough?): every scan wiped them. A decoder
      killed instead of closed (reboot, `kill -9`) never saved either; only the
      10-minute idle exit did, so only back-to-back runs, with the daemon still
      warm, were fast (that is what the ~1:20 measurements were).
    - nothing ran the planning ahead, as `fftw-warmup.sh` does for srsue.

    Now the decoder reads the file at start, merges and writes it after
    planning a new bandwidth and at exit, and `-h`/usage errors `_exit`
    without touching it (`sib-scan.sh` also runs its checks with `HOME=/tmp`,
    which protects the plans with an old decoder binary too). New
    `lte_sib_decoder -w` builds the PHY objects of every bandwidth (1.4, 3,
    5, 10, 20 MHz; ue_sync/MIB/ue_dl, the decimators of the 30.72 MSPS stream and the
    cell search) without an SDR; `sib-scan.sh` runs it at start when the
    decoder is used. Measured on the ARM64 VM from an empty plan file: 374 s,
    once (86/85/80/63/61 s per bandwidth); with the plans saved, 0.26 s. The
    plans live in the `cellcensus_srsran-home` volume, so they survive
    container recreation and reboots; a new machine or a deleted volume pays the
    ~6 minutes once, with progress lines in the run log. The 15 MHz bandwidth
    is not warmed up (the daemon's fixed 30.72 MSPS is not a multiple of its
    23.04 MSPS). A first attempt passed a null handle to `srsran_ue_sync_init`,
    which fails silently (rc -2): the warm-up looked instant (0.3 s) and had
    planned nothing; the per-bandwidth times above are what shows it works.

    2G through the daemon, first 6 runs (2026-10-07): 33-38 cells per run
    (29 before), but only 4, 8, 20, 3, 5, 1 of them with a CGI (SI3), against
    23-24 of 25-30 with `bladeRF-cli`; a strong cell (ARFCN 15, -79 dBm) never
    had one. Run-to-run variation that large points at the samples, not the
    signal: `gsm_decoder` (all cores) was decoding capture i while the daemon
    was still reading the SDR for capture i+1, and a GSM decode needs 1.2 s
    without a gap. `gsm_scan.py` now decodes only after the last capture is
    recorded (costs ~1-2 s). To be checked in the next runs; if the CGI
    ratio stays low, the next suspects are overruns inside the daemon's read
    loop and the plugin's gain/bandwidth defaults against `bladeRF-cli`'s.
    Optional **61.44 MSPS session** (web app: "bladeRF sample rate", passes
    `-r 61.44e6`; `gsm_scan.py` reads the rate from `/tmp/lte_decoder.cfg`):
    2G needs 3 captures (GSM-900 in one, DCS-1800 in two, 46 MHz usable)
    instead of 6. Protocol-tested with the stub only; the LTE side at 61.44
    (32x decimation, 246 MB/s over the virtual USB) is untested.

    A/B at the same place (2026-10-07 12:05, same bladeRF, same antennas),
    the old path (`bladeRF-cli`, 56 MSPS, 1 + 2 captures): 30 cells / 0 with
    CGI, then 32 / 8; the daemon (30.72 MSPS, 6 captures, decode after
    recording): 27-31 / 9-11. So the low CGI count of the day is **not** the
    daemon: the old path gives as few now (the 23-24 of decision 25 were
    measured on another day, perhaps elsewhere). Also confirmed: the third
    `bladeRF-cli` open within 25 s dropped the board (reset, reset,
    disconnect), the same open -> drop pattern as before. `LTE_GSM_KEEP=<dir>`
    keeps the captures (`gsm_scan.py`) to study the missing SI3 offline.

    **Cause of the missing CGI found (2026-10-07):** the daemon ran with
    `-A 2` (RX1 + RX2, the web app's bladeRF default), 245 MB/s over the
    virtual USB: the host stalls for more than the ~35 ms libbladeRF buffers
    and samples are lost, silently (no metadata). A GSM block decode needs
    continuous samples (the BSIC, one burst, still comes out). Same place,
    same daemon, back to back: `-A 2` gave 28, 3, 9, 2, 7, 6, 29, 14, 15, 24,
    24 CGI per run (bimodal, correlated in time, the decoder itself is
    deterministic on a given file); **`-A 1`: 28, 26, 26, 28, 23, 29, 27, 27
    in 8 runs**, 11 s per 2G step. So with "Also 2G" / "2G only" the web app
    now starts the daemon with one antenna (RX1); LTE-only runs keep the
    antennas field. `gsm_scan.py` also re-records a capture once when most
    strong cells have no SI3 (helps about half of the time; the stalls come in
    episodes), and warns when the daemon has two antennas. Open: LTE with two
    antennas would need the stream to switch to RX_X1 for the 2G captures.

    **61.44 MSPS session, measured (2026-10-07, 1 antenna, same place):**
    30 min / 23 runs against 95 min / 54 runs at 30.72 MSPS. LTE step median
    **71 s** (30.72: 58 s), same 15-16 cells per step; 2G step median 11 s
    (30.72: 12 s; 3 captures instead of 6, but each twice the data), same ~33
    cells but **20 CGI on average (2 to 31) against 28.8 (20 to 36)**: 4 runs
    with 2-5 CGI, the same lost samples as with two antennas (61.44 MSPS x 1
    channel is also 246 MB/s). Daemon RSS 720 MB (430), CPU 47 % (28 %). A
    full run takes ~85 s instead of ~70 s. Not worth it: 30.72 MSPS stays the
    default (the web app labels 61.44 as a test). Changing the rate also
    reopens the board, which dropped it once (the first open after the switch).

63. **5G NR, phase 1: SSB + MIB with the bladeRF** (2026-12-22). Goal (agreed
    2026-12-21): decode 5G NR cells like the 4G ones, in three phases: (1) SSB
    search, PCI, RSRP, real MIB; (2) SIB1 (PLMN, TAC, NCI) via PDCCH/PDSCH with
    SI-RNTI; (3) SI messages (SIB2-5). Only the bladeRF can do it (a 3.5 GHz SSB
    is 7.2 MHz wide, plus the CORESET0 later), the HackRF cannot.
    - `worker/sib_decoder/nr_ssb_scan.cc` (built into the image as `nr_ssb_scan`)
      runs srsRAN's `srsran_ssb_search` on a baseband file and prints one JSON
      line (PCI, SSB index, RSRP/EPRE in dBFS, SNR, CFO, MIB). Exit 0 found,
      2 none, 1 error. When the SSB raster does not fall on the subcarrier grid
      (below 3 GHz: 1.2 MHz*N + 50 kHz*M) it rotates the samples digitally.
    - `vol/scripts/nr_scan.py` records one 30.72 MSPS capture per group of SSBs
      within ~25 MHz (one `bladeRF-cli` session for all, or the open
      `lte_sib_decoder` with `rec`; SIGINT to stop), runs `nr_ssb_scan` on each
      and saves a reading per cell: `rat='NR'`, SSB NR-ARFCN in `earfcn`, PCI,
      RSRP, MIB as JSON. The capture centre is tuned so that the first SSB sits
      exactly on the subcarrier grid.
    - Seed list `vol/helpers/earfcns/nr_portugal.txt` (12 SSB NR-ARFCN of n28, n3,
      n1, n78; no cell identities). A full GSCN sweep comes later.
    - RSRP in dBm is an approximation (`dBFS + 30 - gain - 62`, like the 4G
      path): to be calibrated against another scanner at the same place.
    - Tested in the cloud without SDR: srsRAN's real n78 capture (PCI 500, SFN
      978) gives the reference result; converted to a bladeRF-like 30.72 MSPS int16
      capture with noise and CFO up to +-20 kHz it is still found at SNR 0 dB;
      pure noise and an SSB outside the capture give no cell / an error;
      `nr_scan.py` end to end with a fake `bladeRF-cli`. Not yet tested on air.
    - Known caveat: with a large digital rotation the reported CFO can be off by
      a few kHz although the MIB still decodes; the capture centre is tuned to
      avoid the rotation for the first SSB of a group.

    - **First test on air (2026-12-22, VM + bladeRF, antennas for <=2.7 GHz):** the
      whole seed list (12 SSB, 7 captures) takes 5 s to analyse and found MIBs
      (PCI, SFN, CORESET0, SearchSpace0) in n28, n1 and n78. The cells it found
      are the same ones (PCI and carrier) that a commercial drive-test unit
      measured at the same spot the day before, including two co-channel n78
      sectors found in different runs (only the strongest per capture is
      returned). Not found here: 9 of the 12 carriers; three of them were seen
      by the other unit at the same spot (one n28 at about -83 dBm, two n78 at
      about -95 dBm), so those are real misses to investigate (antenna for 3.5
      GHz, SSB at the capture edge, repeated tries), the others had no cell at
      all in its measurements here. RSRP in dBm differs from the other unit by
      about -10 / +5 dB depending on the band: the gain offset needs a per-band
      calibration. n78 gain 40, 50 and 60 made no difference to the cells found.

    - **Weak cells (2026-12-22, from the on-air test):** an independent probe
      (PSS/SSS correlation in numpy) showed a clear SSB at SNR ~0-3 dB for the
      three carriers the scan missed, but `nr_ssb_scan` decoded 1 capture of 9.
      Cause: srsRAN only decodes the PBCH when the DMRS correlation passes 0.5.
      `nr_ssb_scan` now uses 0.2 (`-t` changes it; the PBCH CRC rejects false
      alarms: no cell in pure noise) and, when the whole capture gives nothing,
      retries each 20 ms window (the SSB period) alone. Synthetic captures:
      found down to SNR ~-2 dB instead of ~0 dB. To be confirmed on air.
      `--keep` file names now carry the centre to the kHz.

    **Phase 1 test checklist (VM, bladeRF connected, outside any other scan):**
    1. `docker compose build` (builds `nr_ssb_scan`); `docker compose run --rm worker`.
    2. `python3 scripts/nr_scan.py --dry-run` prints the capture plan (7 captures).
    3. `python3 scripts/nr_scan.py --arfcns 641376 --gain 50 -R /tmp/nr.sqlite` (n78,
       3620.64 MHz): expect `PCI ..., SFN ..., CORESET0 ..., SS0 ...` in ~10 s.
       No cell: try `--gain 40` and `60`, and `--keep /tmp/nr` to keep the capture.
    4. The whole list: `python3 scripts/nr_scan.py -R /tmp/nr.sqlite`; compare PCIs
       and RSRP with the other scanner at the same place.
    5. Paste the output (the `[nr]` lines) back; do not commit the readings.

64. **5G NR, phase 2: SIB1 (PLMN, TAC, NCI)** (2026-12-22). `nr_ssb_scan -1` (and
    `nr_scan.py --sib1`) go on from the MIB to the SIB1 and give the NR cell
    identity. Implemented in `worker/sib_decoder/nr_sib1.h` on srsRAN's `ue_dl_nr`
    (PDCCH search, DCI 1_0, PDSCH, LDPC) and its ASN.1 (`rrc_nr`); what srsRAN
    does not give is done there:
    - **CORESET0** table for {30,30} kHz (TS 38.213 Table 13-4, typed from the
      spec, n78) and {15,15} (Table 13-1; same as srsRAN's); other {SSB, common
      SCS} pairs are reported as `coreset0_table_unsupported`. Its lowest RB is
      `offset` RBs below the common RB that holds SSB subcarrier 0 minus
      `k_SSB` (15 kHz units in FR1; `scs_common` is tried as a fallback unit).
      `k_SSB` > 23 means this SSB has no SIB1 (reported as such, not an error).
    - **SearchSpace0** timing (Table 13-11, FR1, pattern 1): slots `n0` and
      `n0+1` of the frames whose SFN parity matches, first symbol 0, 1, 2 or
      N_CORESET (odd SSB with two sets per slot). srsRAN has none of it.
    - **Frame timing** from the SSB: `t_offset` (start of the CP of the first
      SSB symbol) minus the position of that symbol in its half frame, with the
      exact NR cyclic prefixes (the long CP adds 16 samples at 30.72 MSPS for
      every numerology). Hypotheses tried if the first fails: one CP earlier/later.
    - **Own OFDM demodulator**: srsRAN's `ue_dl_nr` FFT only does 15 kHz, so the
      grid is built here (FFTW), after a digital shift of the capture to a
      *virtual carrier* of CORESET0 width + 4 RB (2 RB guard each side), CFO
      removal (from the SSB), a window starting half a CP early, and the
      **phase compensation** of TS 38.211 5.4 (the carrier phase restarts at
      each symbol; without it the PDSCH DMRS of different symbols do not agree).
    - **CORESET not starting at symbol 0**: srsRAN's PDCCH DMRS assumes it does.
      `worker/pdcch_start_symbol.patch` adds `srsran_coreset_t.start_symbol`
      (used for the DMRS scrambling) and the grid handed to the PDCCH search is
      the slot grid advanced by that many symbols.
    - **DCI padding**: the DCI 1_0 size depends on the initial UL BWP, unknown
      before SIB1: usual sizes (24, 25, 51, 52, 79, 106, 133, 162, 217, 245, 273
      RB, and CORESET0's) are tried until a CRC passes.
    - The SIB1 is saved in the readings as `mcc`, `mnc`, `plmns`, `tac`, `eci`
      (= NCI, 36 bit), `enb_id` (= NCI >> 12), `cell_id` (= NCI & 0xfff), `cgi`
      (`MCC-MNC-NCI`) and the `sib1` JSON. srsRAN's JSON writer leaves `{{` where
      a choice has no name: it is rewritten as `{"setup":{`.
    - `nr_scan.py --sib1`: **one capture per SSB** (0.34 s after the 50 ms
      settling; see below why), centred 2.52 MHz below the SSB: CORESET0 (up to 17.3 MHz, mostly
      below the SSB) then lies inside the +-13.8 MHz usable at 30.72 MSPS and the
      SDR's DC spike stays out of the PSS/SSS. Without `--sib1` nothing changes.

    **Tested in the cloud (no bladeRF there):** srsRAN's capture
    `ue_dl_nr_pci500_rb52_si_coreset0_idx6_s15.36e6.dat` has an SSB and a real
    SIB1 in the same subframe. `nr_ssb_scan -1` on it finds the SSB, derives
    k_SSB = 6, CORESET0 idx 6, SS0 idx 0 from the MIB, gets the frame timing from
    `t_offset` (no timing hypothesis needed), and decodes the SIB1 (PLMN
    001-01, TAC 100, NCI 0x1234501 — a test cell). That validates the SSB timing, k_SSB,
    CORESET0 and SS0 maths, the demodulator, the PDCCH/PDSCH and the ASN.1 at
    15 kHz. **Not validated: 30 kHz** (n78): the CORESET0 table 13-4, long CP at
    30 kHz and the symbol offsets of the SS0 rows with first symbol > 0 only
    follow from the spec. The first on-air n78 run decides.

    **First on-air run (2026-12-22, 5 cells, SIB1 0 of 5) and two bugs it showed.**
    The PDCCH search found DCIs on the two n78 and the n1 cell (so the 30 kHz
    CORESET0 table, the SS0 slots/first symbol and the frame timing are right),
    but the PDSCH failed with `Inconsistent number of RE` (srsRAN never copies the
    MIB's `typeA_pos` into the DMRS config: a `pos3` cell has its PDSCH from
    symbol 3 and the DMRS was still put at symbol 2; fixed in `nr_sib1.h`,
    reproduced offline by forcing pos3 on the test capture). Second: for SSBs off
    the subcarrier grid (n28, 50 kHz raster) `nr_ssb_scan` rotated the capture and
    changed the SSB frequency instead of the centre, which biased srsRAN's
    measured CFO by the rotation (+4 kHz seen) and its NR phase compensation: now
    the capture centre moves by the residual and the SSB keeps its true frequency.
    n28 saturated at gain 50 (2.8 % and 12.8 % clipped samples): 15 is the default.

    **Second on-air run: SIB1 decodes on air** (n78 and n28 cells; the n78 `pos3`
    cell on the first try, so CORESET0 table 13-4, SS0 and the 30 kHz demodulator
    work). Full list with `--sib1`: ~9 s, 5-6 cells, 2-3 with SIB1; some cells
    (one n1 at SNR 9-10 dB, weak n78/n28) still give `no_sib1_found`, and a n78
    cell decodes in about one capture of three regardless of SNR (open). Bug found:
    srsRAN's `bitstring::to_number` computes `ptr[i] << (i * 8)` in `int`, so any
    NCI >= 2^31 came out wrong (sign extension, 5th byte lost); `nr_sib1.h` now
    builds TAC and NCI bit by bit. A SIB1 without `trackingAreaCode` (optional) is
    saved with a NULL TAC instead of -1.

    `nr_ssb_scan -1 -v` prints every SIB1 attempt on stderr (slot, SFN, first symbol, best PDCCH DMRS
    correlation, DCIs found, PDSCH CRC): ~1.0 = a real PDCCH was demodulated, ~0.2-0.3 = noise.

    **Why 0.34 s:** the `-v` diagnostics showed that several cells (n1, one n78) send
    the SIB1 PDCCH only every 160 ms (SFN multiple of 16; another n78 cell every
    40 ms), not every 20 ms as the SS0 table allows. A 120 ms capture then often
    holds no SIB1 at all, and the decoder also looked only forward from the SSB's
    frame. Now it looks at every frame of the capture, before and after the SSB, and
    `--sib1` captures 0.34 s (on air: 431070 SIB1 3 of 4, 641376 2 of 4 at that
    length, against 0 of 3 and 1 of 3 at 0.12 s).

    **Third on-air run (0.34 s captures):** two full-list runs, 6 cells with MIB in
    ~18 s each, SIB1 on 4 and 3 of them; every cell with decent signal (n28, n1 and
    both n78) gave SIB1 at least once. The cells at SNR < 3 dB give no PDCCH at all.
    One n78 capture had a DCI whose PDSCH passes the CRC but is not a SIB1
    (`not_sib1`, rv=1): under investigation, `-v` now prints the payload bytes.
    `nr_scan.py` uses `time.monotonic()` (chronyd stepped the VM clock by 553 s in
    the middle of one run).

    **Phase 3 (SIB2-5), written 2026-12-22, validated only offline.** `nr_ssb_scan -2`
    (`nr_scan.py --si`, capture `--si-secs`, default 1.3 s) = SIB1 as before, then a
    second pass over the same capture with the geometry that decoded the SIB1
    (unit of k_SSB, timing hypothesis, UL BWP size): every SearchSpace0 occasion of
    the capture is tried and each DCI with the SI indicator set is decoded as a
    `BCCH-DL-SCH` message with `systemInformation`. All SIBs (2, 3, 4, 5, 6...)
    of every message are kept, the first copy of each combination. Decisions:
    - the SI window of each message is *not* computed: with one hypothesis per
      occasion trying all of them costs milliseconds, and it avoids getting the
      window formula of TS 38.331 5.2.2.3.2 wrong (the SIB1's `si-WindowLength`
      and periodicities are only reported, with what is announced vs. found);
    - only `searchSpaceOtherSystemInformation = 0` (= the SS0 occasions, TS 38.213
      13) is implemented; a cell announcing another search space is reported
      (`si_search_space`) and probably gives nothing;
    - over a second the sample clock error moves the slots by about a CP: if
      fewer SI messages than announced are found, the frame length is stretched by
      +-CFO/carrier and the pass repeated (bladeRF: LO and sample clock share one
      reference). The SIB1 search now covers the whole capture too;
    - SI periods are 8-512 frames: 1.3 s covers up to rf128. A message with a
      longer period (often SIB4/5/6...) needs `--si-secs` 2.6 or 5.2 (decision 69 does it
      automatically for the cells that miss a SIB) (~0.25 GB of
      RAM per second in `nr_ssb_scan`, which reads the capture as complex float);
    - readings: `sib2`..`sib9` columns of the readings DB with the SIB as JSON
      (names as in the ASN.1 module).
    Cloud checks: the SI loop runs on the srsRAN SIB1 vector with `-2 -T`
    (`-T`: the SI pass accepts the SIB1 itself, so it finds it again through the
    new code path: 4 tries, 1 message), and a synthetic SystemInformation
    (sib2 + sib3) packs, unpacks, becomes JSON and is not stored twice. There is
    no real SI capture in the cloud: whether the SI DCI/PDSCH decode on air is the
    VM's job (checklist below).

    **First on-air phase 3 run (2 cells): no SIBs, because both cells send their SI
    in `searchSpaceOtherSystemInformation = 1`, not in SearchSpace0.** Fixed: the
    SIB1's `pdcch-ConfigCommon` search space (slot periodicity + offset, duration,
    symbol bitmap, candidates per aggregation level; CORESET0 only) is parsed and
    the SI pass tries exactly its occasions (type 0A); it falls back to the SS0
    occasions when the search space is 0 or unusable. Also from that run: a
    PDSCH whose payload is all zeros passes the LDPC CRC (an all-zero word is a
    valid codeword) and used to give `not_sib1`; blocks of zeros are now
    rejected (`zero_payload`). The announced SIB names are normalised
    (`sibType2` -> `sib2`) so "got" and "announced" compare. `nr_scan.py` exits
    with 1 when every capture failed (bladeRF gone from the USB). The srsRAN SIB1
    vector has such a search space (period 1, symbol 0, one AL4 candidate): parsed
    correctly in the cloud, but it carries no SI message to decode.

    **Second phase 3 on-air analysis (saved captures, 2 cells):** with the right
    search space one cell now gets its SI DCIs (SI-RNTI, type 0A, slot 7, every 32
    frames) but srsRAN stops at `Row not implemented`: TS 38.214 Table
    5.1.2.1.1-1 row 2 (SI-RNTI, type 0A) is not in the pinned srsRAN. New
    `worker/si_time_ra_0a.patch` (fifth patch, in the Dockerfile) uses the
    `pdsch-TimeDomainAllocationList` of the SIB1's pdsch-ConfigCommon, which the
    decoder now reads (SLIV, k0, mapping type), or Default A if the SIB1 has none.
    The other cell shows PDCCH energy in the SI window (first frame, slot 5,
    symbol 0, DMRS correlation only 0.3-0.4) that does not decode with the one
    configured AL8 candidate: the SI pass now also tries up to 2 candidates at
    every level >= 2 (the CRC is RNTI-masked, so extra candidates do not give false
    messages).

    **Third phase 3 analysis (saved captures):** the TDRA fix works (no more
    `Row not implemented`) but on 648480 every SI PDSCH fails the CRC (QPSK mcs 1,
    S=2 L=12 on a `pos3` cell; the SIB1 of the same cell decodes), and on 154570 a
    strong PDCCH DMRS (corr 0.93) in slot 5 symbol 0 of the first frame of each SI
    window gives no DCI. Both are not understood yet, so `-v` in the SI pass now
    prints every PDCCH candidate with correlation > 0.3 (AL, first CCE, EVM, CRC)
    and, on a PDSCH CRC failure, the grant (S, L, k, mapping, DMRS position and
    additional positions, MCS, RV, RE count, EVM). `nr_scan.py` keeps the output
    of `bladeRF-cli` and prints its last lines when a capture fails ("No bladeRF
    device(s) available"). Note for the web app: its persistent `lte_sib_decoder`
    keeps the bladeRF open, so `nr_scan.py` in another container cannot capture
    until the web app is idle/restarted.

    **DMRS reference point of the other SI messages (VM analysis, 648480):** the
    PDSCH DMRS sequence is indexed from CORESET0's lowest RB only for a PDSCH of a
    Type0-PDCCH search space (SIB1); every other SI message counts from common RB 0
    (TS 38.211 7.4.1.1.2; srsRAN applies the CORESET0 reference to every SI-RNTI).
    A wrong sequence offset gives a bad channel estimate and always a CRC failure.
    When the SI comes from `searchSpaceOtherSystemInformation != 0` the decoder now
    offsets the sequence by the CRB index of CORESET0's lowest RB
    (`offsetToPointA * 15 kHz / scs - CORESET0 offset`, from the SIB1 and the MIB):
    srsRAN subtracts `reference_point_k_rb` from the grid RB index, so a negative
    value adds it. Unverified on air. For 154570 the VM found two separate AL4
    PDCCHs (CCE 0 and 4, DMRS corr up to 0.93) in the first frame of each SI window
    that do not pass the SI-RNTI CRC (the configured candidate is one AL8): `-v` now
    also tries the P-RNTI on those occasions and prints a paging DCI if it finds one.

    **Phase 3 works on air (2026-12-22):** with the DMRS reference fix, 648480,
    431070 and 641376 each receive every SIB they announce (sib2/3/5, sib2-5,
    sib2-5), one cell at a time (7-8 s each) and in the whole-list run (66 s, 6
    cells with MIB, 4 with SIB1, 3 with SIB2-5); the readings DB columns
    `sib2`..`sib5` match. 154570 (n28) still gets no SI: two AL4 PDCCHs with DMRS
    correlation up to 0.9 in the first frame of each SI window fail the SI-RNTI CRC
    (and the P-RNTI one). New `worker/pdcch_crc_residual.patch` (sixth patch):
    `srsran_pdcch_nr_res_t.crc_residual` = recomputed CRC xor received CRC; if its
    upper 8 bits are 0 the polar decoding was right and the low 16 bits are the
    RNTI used xor the real RNTI, so `-v` now prints "the RNTI of this PDCCH is
    probably 0x...." for every candidate that decodes but has another RNTI.
    The SIB1 line of `nr_scan.py` shows the SIB1 geometry again (it used to show
    the last SI message's).

    **154570 (n28), 3rd analysis:** the AL2/AL4 candidates decode to the same
    garbage in different windows (so the transmitted content is fixed, as SI is),
    no RNTI is recognisable, and the one configured AL8 candidate shows DMRS
    correlation 0.35-0.41 and is never decoded: srsRAN skips candidates below
    `pdcch_dmrs_corr_thr` 0.5. Hypothesis: one AL8 DCI whose correlation over the
    8 CCEs drops (precoder changing between halves) while each half reaches 0.9.
    The SI pass now lowers the threshold to 0.2 (the 24-bit CRC rejects false
    candidates). Full list on air with `--si` after the CRC-residual patch: 64.7 s,
    no regressions. Untested for 154570.

    **Phase 3 complete on air (2026-12-22):** the lower correlation threshold made
    154570's AL8 DCI decode (CRC ok at correlation 0.35-0.41; `sii=1`, then sib2 +
    sib4). Last full list with `--si`: 61.4 s, 6 cells with MIB, 5 with SIB1, and
    all 5 got every SIB they announce (154570, 431070, 637632, 648480; 641376
    failed SIB1 in that run at SNR 1.4 dB, it decoded in others). Open: cells
    below ~2 dB SNR (156750), several PCIs per carrier, per-band RSRP
    calibration, n78 637632 is now decoded at SNR 7 dB.

    **Phase 2 test checklist (VM, bladeRF connected):**
    1. `git pull`, `docker compose build` (applies the new patch: the srsRAN part
       is rebuilt, ~15-20 min on arm64).
    2. Self-test, inside the container, no radio needed:
       `nr_sib1_selftest -i /srsRAN_4G/lib/src/phy/ue/test/ue_dl_nr_pci500_rb52_si_coreset0_idx6_s15.36e6.dat -r 15.36e6 -c 1842.5e6 -s 1840.25e6 -p 500 -C 6 -k 6 -n 0`
       must print `ok=1` and `mcc=001 mnc=01 tac=100`.
    3. `python3 scripts/nr_scan.py --sib1 --arfcns 648480 --gain 50 -R /tmp/nr.sqlite`
       (n78): expect the `[nr]` PCI line plus `SIB1: PLMN ..., TAC ..., NCI ...`;
       if `SIB1: not decoded (<why>)`, add `--keep /tmp/nr` and paste the lines
       (`no_sib1_found` with `tries` > 0 means the geometry is wrong or the signal
       too weak; compare with the Securcube TAC/NCI of that cell).
    4. Same for the other decoded cells (n28 154570 and 156750, n1 431070, n78
       641376); then the whole list with `--sib1`.
    5. Paste the output back; do not commit readings, PCIs, TACs or NCIs.

    **Phase 3 test checklist (VM, bladeRF connected):**
    1. `git pull`, `docker compose build` (only the last layers).
    2. `python3 scripts/nr_scan.py --si --arfcns 648480 -R /tmp/nr.sqlite --keep /tmp/nr`
       (1.3 s capture): expect the SIB1 line and `SI: got sib2 sib3 ...; announced
       ... (sib2 every N fr, ...)`. Report got vs announced per cell.
    3. For a cell where an announced SIB is missing: re-run `nr_ssb_scan -2 -v` on
       the kept capture and paste the `try`/`DCI`/`PDSCH` lines of the SI pass
       (SI DCIs have `sii=1`); also try `--si-secs 2.6` (SIB with a long period).
    4. Whole list with `--si`: time, cells, SIB1 and SIB2-5 per cell (no TACs/NCIs).
    5. `sqlite3 /tmp/nr.sqlite 'select earfcn, sib2 is not null, sib3 is not null,
       sib4 is not null, sib5 is not null from readings'` to check the DB columns.

65. **Web app: technology and band notation** (2026-12-22). Every reading shows its
    technology as a coloured badge, **5G** (NR, violet), **4G** (LTE, blue) or
    **2G** (GSM, amber), in a new "Tech" column before the band; the band uses the
    3GPP notation of each system: `B20` (LTE), `n78` (NR), `GSM900` / `DCS1800`
    (the numbers collide: B1/n1, B3/n3, B28/n28 are the same frequencies on
    different technologies, so the band alone does not say what was heard). The
    same badge is in the map popups, and the marker ring takes the colour of the
    technology of the strongest reading at that place. A "Technology" filter next
    to the scan filter; the default sort is technology first (5G, 4G, 2G), newest
    first inside each (a saved sort in the browser still wins; the Tech column sorts
    like the others). The reading detail of an NR cell says NR-ARFCN / SSB
    frequency / NCI / gNB ID instead of EARFCN / DL frequency / ECI / eNB ID. The
    server now reports `rat` as `LTE` for old rows (NULL in the database).
    The demo database (`vol/webapp/demo/make_demo_db.py`, fictitious data) has NR
    readings too. After pulling: `sudo systemctl restart cellcensus-webapp`.

66. **Web app: 5G NR scans** (2026-12-22). New mode **"5G only (NR, bladeRF)"** and a
    checkbox **"Also 5G (NR, bladeRF)"** (after LTE and 2G, like "Also 2G"; remembered
    per browser). The step runs `vol/scripts/nr_scan.py --si`: SSB search, MIB, SIB1 and
    SIB2-5 (the depth validated on air, ~1 min for the list) on the **known list plus the
    learned carriers**: `helpers/earfcns/nr_portugal.txt` and every NR-ARFCN that already
    gave an `NR` reading in the database, ascending. SIB4/SIB5 neighbours of decoded cells
    are not followed yet. bladeRF only (a 30.72 MSPS capture of n78 is beyond a HackRF):
    other SDRs get an error. Band, gain and ppm fields do not apply (gains are chosen per
    frequency by `nr_scan.py`: 15 below 1 GHz, 40 up to 3 GHz, 50 above). With 5G ticked the
    bladeRF uses RX1 only (as with 2G). The scan list shows "5G" for these scans and the
    status line follows `[nr]` lines (task "5G capture", current NR-ARFCN). A persistent
    `lte_sib_decoder` must run at 30.72 MSPS (the default) or `nr_scan.py` asks to stop it.
    **Tested in the VM (2026-12-22)**: "5G only" 65 s, 5 cells with MIB, 4 with SIB1 and
    SIB2-5; Portugal preset + 2G + 5G 183 s (LTE 88 s, 2G 15 s, 5G 80 s), in order and
    without errors; HackRF gets the "needs a bladeRF" error. Known: the BW column is empty
    for NR (carrier bandwidth is in SIB1, not parsed yet); at 61.44 MSPS the 5G step fails
    (the run log warns); a persistent decoder started by the web app keeps the bladeRF, so a
    manual `nr_scan.py` in another container fails meanwhile.
    **BW column for NR (2026-12-22)**: `nr_scan.py` now saves `bandwidth_mhz` from the SIB1
    (`servingCellConfigCommon.downlinkConfigCommon.frequencyInfoDL.scs-SpecificCarrierList`, the
    widest `carrierBandwidth`), matched to the FR1 channel bandwidths of TS 38.101-1 table
    5.3.2-1 (e.g. 273 PRB at 30 kHz = 100 MHz, 52 PRB at 15 kHz = 10 MHz; an off-table value
    falls back to 12 x PRB x SCS). Only readings with a decoded SIB1 get it; old NR readings are back-filled from their
    stored SIB1 when the database is opened (`readings_db.connect`), so no rescan is needed.
    The helper lives in `readings_db.py`. Tested on srsRAN's real SIB1 vector (52 PRB, 15 kHz -> 10 MHz).
    **Original test steps**: restart the service, pick "5G only", Run: the readings table must
    fill with 5G badges and the log with `[nr] ...` lines; then tick "Also 5G" with the
    Portugal preset and check that LTE, 2G and 5G steps run in order.

67. **5G NR: SIB4 neighbours, second cell per carrier, RSRP offsets** (2026-12-22).
    *Neighbours*: `nr_scan.py` (with `--si`) reads the `dl-CarrierFreq` of every
    `interFreqCarrierFreqList` in the SIB4 of the cells it decoded and checks the ones it
    did not have yet in a further round (at most 3 rounds: the list, its neighbours, theirs),
    keeping those inside a known NR band and on the synchronisation raster (n78/n77: every
    96th NR-ARFCN from 600000, so no capture is wasted on a value that cannot be an SSB).
    The log says `[nr] SIB4 neighbours to check: ...`; `--no-neighbours` turns it off. The
    web app gets it for free, and the cells found are learned (the list adds every NR-ARFCN
    that gave a reading). SIB5 (E-UTRA neighbours) is not used. *Second cell per carrier*:
    `worker/ssb_exclude_nid2.patch` (srsRAN) lets the SSB search skip given N_id_2 values;
    `nr_ssb_scan -m` searches again without the N_id_2 of the strongest cell (twice at most) and
    reports the cells it finds under `"others"`, each decoded like the first (MIB, SIB1, SIB2-5);
    `nr_scan.py` saves each as its own reading (log marker `[additional cell N on this carrier]`;
    `--single` turns it off). It finds cells whose PCI differs mod 3 (sectors of one site usually
    do) and are not below the strongest one's PSS correlation noise; two cells with the same PCI
    mod 3 stay invisible. Tested in the cloud on a synthetic mix (srsRAN's real SIB1 capture plus a
    generated SSB of PCI 501, 2.7 dB weaker): without `-m` only PCI 500, with `-m` PCI 501 in
    `others` with its MIB (SFN right); not yet on air. *RSRP offsets*: no calibration reference was
    available, so the mechanism is there but the table is empty: `vol/helpers/rsrp_offsets_nr.json`
    (`{"n78": -3.5}`, dB added per band; `nr_scan.py` passes them to `nr_ssb_scan -O`). To
    measure one: same cell, same place, reference RSRP (phone field-test mode, Securcube) minus the
    CellCensus RSRP, median over several cells of the band; then write it in the file.
    **Tested on air (VM, 2026-12-22)**: full list `--si` 69.7 s with `-m` (7 cells, 1 additional) vs 60.7 s
    with `--single` (6 cells); the additional cell of 648480 decoded MIB, SIB1 and every announced SIB;
    a forced run with three carriers found a third cell (SNR -4 dB, SIB1 and SIB2/3/5 decoded, so real) and
    the "5G only" web run showed up to 3 cells on one carrier as separate rows; the number of cells per
    carrier varies between runs (cells alternate as the strongest). SIB4 rounds: none in the full list
    (the advertised carriers were already in it); forced run: one round, 3 new carriers, all gave a cell, +20 s.
    BW column: 10/20/100/90 MHz, old readings back-filled. Open: on 641376 the strongest cell (SNR 9) once gave
    no SIB1 while a weaker one did (co-channel interference? keep a capture with `--keep` next time).
    **SIB1 PDCCH correlation threshold (2026-12-22)**: 10 consecutive captures of 641376 gave SIB1 in only 4/10
    (SNR -5 to 9 dB; `no_sib1_found`, 9360 tries, no PDCCH candidate above DMRS correlation 0.42, best at the
    expected slot/symbol). srsRAN skips candidates below 0.5; the SI pass already used 0.2. The same ten
    captures with 0.2 in the SIB1 pass: 9/10, the four that decoded before are byte-identical, +0.5-0.8 s on
    the failing ones (found by the VM session on a temporary copy). Now `args.pdcch_dmrs_corr_thr = 0.2` at
    initialisation (`nr_sib1.h`), for SIB1 and SI. Still the DCI CRC that accepts or rejects a candidate.
    **Confirmed on air (VM, 2 full lists with `--si`)**: every cell found gave SIB1 and every announced SIB
    (5/5 and 7/7, 641376 at SNR -3.9 and 1.8 dB included), 71.3 s and 75.7 s (was 69.7 s, +2-6 s), and no false
    SIB1: PLMN, TAC and NCI identical for the same cell across runs, no NCI on two PCIs.
    **Test checklist (VM, bladeRF)**: 1) `nr_scan.py --si` on the Portugal list: the log must show
    the SIB4 neighbour rounds (cells already in the list are not repeated) and the total time;
    2) look for `[additional cell N on this carrier]` lines (count them, and check that the main cell of
    each carrier is unchanged vs. `--single`); 3) no identifiers in the report.

68. **LTE neighbours from the SIB5 of 5G cells** (2026-12-22). The NR SIB5 lists the
    LTE carriers (`carrierFreqListEUTRA[].carrierFreq`, an EARFCN) that a 5G cell
    advertises for reselection. `update_learned` (web app server) now reads the `sib5` of
    every NR reading and adds those EARFCNs to the learned list (field
    `last_advertised_nr`, plus the operator PLMNs), exactly like the LTE SIB5 ones: the
    next LTE known-EARFCN run (the Portugal preset) checks them, and the Known EARFCNs
    panel shows `5G SIB5` as the source. Learning only: nothing extra is scanned in
    the 5G step, by the user's choice (a same-run LTE check would switch the bladeRF
    between decoder modes). Tested in the cloud with a synthetic NR SIB5 (names checked
    against srsRAN's ASN.1 JSON writer); to see it on air a cell must broadcast a SIB5
    (checked on air, VM, 2026-12-22: of the cells with SIB1, three
    carriers emit SIB5 (2 of them list the same four LTE EARFCNs in B1/B3/B7/B20, one a
    neighbouring set), one does not announce it. The SIB5 holds no band or PLMN, only
    per-carrier EARFCN, bandwidth, priority and thresholds. All 8 EARFCNs it names were already in
    the Portugal list and read by LTE scans, so nothing new was learned yet; the panel
    shows `5G SIB5` on them).

69. **Long capture for SIBs that did not arrive** (2026-12-22). With `--si` the first
    capture is 1.3 s (SI periods up to 128 frames). If the SIB1 says that a SIB is
    broadcast and its SI message was not decoded, `nr_scan.py` records the carrier again
    after the round (the bladeRF is free then), with a length of one period of the longest
    missing message plus 0.3 s, at least twice `--si-secs`, at most `--long-secs` (default 5.6 s:
    covers rf512 = 5.12 s; ~0.7 GB of file, ~1.4 GB more as float in `nr_ssb_scan`). It
    analyses it with `--si` again and only **adds** the SIBs the saved reading lacks (matched
    by PCI only, the SSB index varies between captures; a cell without SIB1 in the long capture is logged; a SIB that is already there is never overwritten, `fill_si`). Costs
    time only for the cells that miss something (one extra capture + analysis each, ~7-12 s).
    `--no-long` turns it off; the log line is `SIBs with a period longer than ... missing`
    and `PCI n: long capture added sibN`. Tested on air (VM, `--si-secs 0.4`): 154570's missing SIB2 and SIB4 were added by a
    0.9 s capture (+8 s per carrier, recording and analysis), no existing SIB changed
    (audit trigger on the DB), normal run: never triggered (73 s, 6 cells, all SIBs); memory
    fine. The ~5 s capture itself is not exercised yet (no cell has such periods). So far every cell got every announced SIB in 1.3 s, so the pass
    may never trigger; to force it on the VM use `--si-secs 0.4` (SIB4/5 are then
    missing on purpose) and check that the long capture brings them in.

70. **LTE decoder: payload of a BCCH-DL-SCH that does not unpack** (2026-12-22). On the
    first run at a new place the web app log had 57 srsRAN "Decoding failure" lines, all from
    `lte_sib_decoder` (6200: 30, 1700: 22, a few elsewhere), and no payload to tell what
    they were (SI message with SIB2 failing at `ue-TimersAndConstants.t311`, or "unpacking up
    to 32 bits"); every SIB of those carriers arrived anyway. Now `handle_dlsch` prints, when
    the CRC is good but the ASN.1 does not unpack, `EARFCN n: BCCH-DL-SCH payload did not
    unpack (N bytes): <hex>` (first 48 bytes, at most 5 per carrier). Next time: if the hex is
    a SIB2 with an extension the pinned srsRAN does not know, it is harmless; if the bytes
    look like noise, it is a CRC false positive. Needs `docker compose build` (image rebuild);
    syntax-checked only, not run.

71. **LTE decoder: an all-zero transport block is not a message** (2026-12-22). The payload
    logging of decision 70 showed what the "Decoding failure" lines at a new place were:
    22-byte blocks of zeros (3 in a row, 10 ms apart, 6200) that passed the PDSCH CRC. The
    CRC-24 of an all-zero block is zero, so noise that decodes to zeros "passes". A longer
    block of zeros even unpacks as a SIB2 with every field at its minimum: one such SIB2 had
    been saved (1 of 99 SIB2 in the author's database; cleared by hand, see below).
    `decode_si` now sets `crc = false` for a block of zeros, so the soft buffer and the other
    redundancy versions go on, and prints `EARFCN n: all-zero payload with a good CRC ignored (N
    bytes)` (first 2 per carrier). The 13 "up to 32 bits" lines (no payload shown) are a
    separate matter, not yet understood. Needs an image rebuild; syntax-checked only.
    Cleaning a wrong SIB2 from a database: `UPDATE readings SET sib2 = NULL WHERE id = <n>`
    (back the file up first).

72. **LTE decoder: a radio failure is an error, not "no cell"** (2026-12-22). In the VM the
    bladeRF dropped off the USB bus for ~40 s (`RX failed` lines first); the decoder answered
    `nocell` for the carriers it could not read, which looks like an empty carrier in the
    results. `recv_cb` now counts failed reads from the radio (`g_rx_fail`; a read past the end
    of a wide capture does not count); if one happened during the PSS/SSS search of a carrier
    that found nothing, `process_carrier` prints `EARFCN n: N radio read(s) failed during the
    search: reported as error, not as no cell` and answers `error`. `sib-scan.sh` treats `done
    <earfcn> error` like the `RX failed` text it already watched for (3 carriers in a row without
    a MIB stop the scan with the "SDR stopped answering" message). In wide mode an
    `error` still means "decode it live later", as before. Needs an image rebuild; syntax-checked
    only. Also: PR #7 tested on air (VM, 3 runs of 6 carriers): 0 `Decoding failure` and 0 `did not
    unpack` (57 before), the ignore message twice, no all-minimum SIB2, every SIB that arrived
    before still arrives, 10/10 repeated runs; the 14 "up to 32 bits" lines remain (they appear when
    a carrier completes its SIBs, with no failure) and are harmless so far.

73. **LTE decoder: radio failures during the SIB phase are reported** (2026-12-22). Decision 72
    covered the PSS/SSS search only; a read that failed after the cell was found still ended as
    `mib` or `sib1`, indistinguishable from a cell that simply never sent the rest. The status stays
    (the decoded MIB/SIBs are kept and saved), but when the radio reads failed during the SIB phase of a
    carrier that did not finish, the decoder prints `EARFCN n: N radio read(s) failed while decoding
    the SIBs: the result is probably incomplete`. `sib-scan.sh` shows it in the log and counts it
    with the other SDR error texts (`RX failed`...), but, as before, a carrier whose MIB was saved does not
    count towards the "SDR stopped answering" stop. Needs an image rebuild; syntax-checked only.
    Regression check of PR #8 on air (VM, 2 runs): no new lines, no ASN.1 failures; carriers
    that gave only MIB in one run (6400, 3625) gave SIBs in the other (normal run-to-run
    variation of the weak cells).

74. **ASN.1: unknown extension content over 32 bits is skipped** (2026-12-22). The "This method
    only supports unpacking up to 32 bits" lines that `lte_sib_decoder` printed when a carrier
    completed its SIBs (14 in one run, no failure around them) come from srsRAN's
    `varlength_field_unpack_guard`: an ASN.1 extension is length-prefixed, and when it carries more than
    the fields the pinned srsRAN knows (content from newer releases) the destructor skipped the rest by
    unpacking it into a `uint32_t`, which gives up (and logs) above 32 bits and skips nothing. A
    unit test (marker byte after a 10-byte extension with 1 known byte) reads the extension's own bytes
    instead of the marker with the old code. So the next item in the same message was parsed from the
    wrong place; for a SIB2 whose extension is the last field of its SI message it did no harm, but
    it could damage a SIB3 sharing the message. `worker/asn1_ext_skip.patch` skips the whole padding
    with `advance_bits` (identical below 33 bits, so nothing changes for the cases that worked); it also
    applies to the NR decoders (same library). Regression in the cloud: NR SIB1 and SI vector
    unchanged (SIB1 ok, same TAC/NCI/PCI, 1 SI message). Needs `docker compose build`; after it the "32 bits"
    lines should be gone and some SIBs that had odd values (a SIB3 behind a long SIB2 extension) may
    now decode differently: compare a run before/after if in doubt.
    **On air (VM, 3 runs of 10 carriers)**: 0 "32 bits" lines (14 before), 0 "Decoding failure", 0 "did not
    unpack"; SIB content equal to the previous run except two fields that changed in the network
    (a SIB1 value tag, one PUCCH value in a SIB2), none at their minimum; times 51/67/43 s.
75. `nr_scan.py --long-min SECS` (2026-12-22): shortest duration of the long recapture of decision 69
    (default 0). To exercise the ~5 s capture on air without a cell that needs it: `--si-secs 0.4
    --long-min 5 --arfcns <a cell that then misses SIBs>`; it also shows the time and the memory of such a
    capture (~0.7 GB file + ~1.4 GB for the analysis).
    **On air**: `--si-secs 0.4 --long-min 5` recorded 5.0 s, 22.3 s from "recording" to the result (25 s
    with the analysis), the free memory fell from 13.9 to 10.4 GB (~3.5 GB), no errors; it added the missing SIB2
    of a cell (its SIB5, announced, still did not come, at an SNR of about -12 dB). A full 5G list the same
    evening: 3 cells in 116 s, weaker than earlier (5G uses RX1 only, LTE both RX1 and RX2: a loose RX1 antenna after reconnecting the bladeRF would
    show up like this; to be checked).

76. Comparison with the Securcube BTS Tracker (2026-12-23): one ~190 km drive (5 h) with both systems running
    (Securcube: 25 698 rows; CellCensus: 159 scans, 2 375 readings, full 4G+2G+5G cycle ~3.3 min). Cells were paired by
    identity (LTE operator+ECI, NR operator+NCI, GSM operator+LAC+CI) and readings of the same cell within 60 s
    (median distance between the two positions 140 m, RSRP correlation ~0.55). Only aggregates are kept here;
    the raw data and the analysis notes stay out of the repository.
    - **Coverage**, per scan window: carriers (operator x channel) seen by the Securcube that CellCensus also found:
      LTE 87 %, NR 71 % (91 % when strong), GSM 66 %. Single cells: LTE 39 %, GSM 55 %, NR 26 %. Main cause: CellCensus
      returns one cell per carrier (Securcube sees 2.0 per LTE carrier and 2.6 per NR carrier in the same window),
      plus the slower cycle. NR carriers 516970 and 528030 (2600 MHz) were seen by the Securcube in 15 scans and are not
      in the known list. LTE carriers that often give nothing: 6400 and 3625 (~35 %), 300 (~29 %).
    - **Identity**: TAC equal in 533 of 533 common LTE readings; CGI present in 98 % of LTE and 81 % of NR readings
      (GSM cell id 75 %). CellCensus also decoded 140 LTE and 76 NR cells the Securcube did not list.
    - **RSRP** (CellCensus minus Securcube, median): LTE +26 (B8, 5 MHz) to +40 dB (B3); by channel width 5 / 10 / 20 MHz
      = +26 / +32 / +39 dB (about 6-7 dB per doubling, so probably the missing FFT-size normalisation); the LTE
      value includes the noise floor (regression slope 0.2-0.4). NR: n28 +13, n1 0, n78 -8 dB. GSM -21 (900) and
      -29 dB (1800), a different quantity (carrier RSSI). These offsets are systematic but come from one drive.
    - **Next**: several cells per carrier (LTE and NR), RSRP calibration (FFT normalisation, noise subtraction,
      offsets per band and width, NR via `rsrp_offsets_nr.json`), add NR 516970/528030, look at LTE 6400/3625/300 and GSM
      detection, then a second drive to validate the calibration.

77. **LTE: several cells per carrier** (2026-12-23, `lte_sib_decoder -N`, `sib-scan.sh -N`; cloud-tested for syntax
    only, NOT yet run on air). Decision 76 found that CellCensus returned one cell per carrier while the Securcube sees
    2.0 per LTE carrier. The PSS/SSS search already returns up to three candidates per carrier (one per N_id_2, PSR
    order) but the decoder stopped at the first one whose MIB decoded. Now the candidates the first search saw after
    that one are kept and, once the first cell is finished, each is locked on (no new search: a PSS group the search did not
    see costs nothing), its MIB is decoded and the whole chain (SIB1, SI messages, RSRP) runs again with its own state.
    - Up to `-N` cells per carrier (default 3; `-N 1` = the old behaviour). A candidate whose MIB does not decode is dropped
      (`PCI n seen by the search, no MIB: not a cell here`). A cell left at the MIB or SIB1 gets one more try.
    - Each extra cell has its own log (`<log>.cell2`, `.cell3`), announced as `extra <earfcn> <file>` before `done`.
      `sib-scan.sh` saves each with `parse_save_sib.py` as **its own reading** (own PCI, CGI, RSRP, SIBs); `cells.sqlite`
      (legacy, one row per EARFCN) only gets the first cell. It works in the single-carrier, `scan` and `wide` paths.
    - An image without `-N` makes `sib-scan.sh` print a note and keep one cell per carrier.
    - **Limits**: two sectors with the same N_id_2 (PCI mod 3) have the same PSS and come out as one candidate; the
      candidates are those of the first search only, so a cell the first search missed is not found; each extra cell
      costs seconds (SI wait). **Test on air** (VM): `sib-scan.sh -X -K "6200 6400 3625 1300" ...` and compare the
      readings per EARFCN and the run time with `-N 1`; look for `extra` lines and for PCIs per carrier.
      Not done: the same for 5G (next PR; `nr_ssb_scan -m` already takes a second cell).
    - **First on-air test (VM, 4 runs of 10 carriers): FAILED, then fixed.** `parse_save_sib.py` reuses the reading of the same
      (scan, EARFCN) to complete a retry, so an extra cell overwrote the PCI, MIB, RSRP and bandwidth of the first cell's
      reading (CGI and SIBs stayed the first cell's: a PCI from one cell with the identity of another). Fix:
      `parse_save_sib.py --new-reading` (always its own row), passed by `sib-scan.sh` for the extra logs; reproduced
      and checked in the cloud with two fake logs for one EARFCN (old behaviour: 1 row with the second PCI; now 2 rows).
    - What that run also showed: real extra cells were rare here (2 MIB-only candidates in 4 runs, none with SIB1; 7 of the
      candidates per run did not decode a MIB), and the run took 21-42 % longer with `-N 3` (the failed candidates and
      the extra cells). The decoder now prints the PSR of each candidate and of each extra cell, so a PSR threshold
      can be chosen from data instead of guessing. The gain is expected where sectors of one site share a carrier
      (the Securcube drive), not at every place.
    - Seen in the same test and not caused by this change: changing `-N` restarts the persistent decoder (its settings are
      compared), and reopening the bladeRF in the VM dropped it from the USB bus once (19:25-19:31); `sib-scan.sh` then
      went through every carrier with "Unable to open device", exited 0 and did not stop after 3 SDR errors. To be fixed
      separately (open item).
    - **Second on-air test (e3a0e70, 3 runs of the same 10 carriers, `-N 3`)**: the merge bug is gone (extra cells are their own
      rows, different PCI, no mixed SIBs; `cells.sqlite` still one row per EARFCN; first cell of each EARFCN unchanged);
      0 radio/decoding errors; 64 s on average (59-68) against 75 s for the one valid `-N 1` run (so no measurable cost);
      11 / 10 / 11 readings, 7.7 complete on average. Extra cells seen: 3 in 3 runs, all MIB only (PSR 2.7-3.6; no SIB1,
      hence no RSRP: likely weak sectors under the interference of the strongest cell of the carrier). Candidates that
      gave no MIB: 20 in 3 runs, PSR 2.0-5.2, no clean threshold (one real cell gave "no MIB" at 4.4 and 5.2 and a MIB
      at 2.7; dropping PSR < 2.4 would remove 11 of 20). So: default kept at 3, the gain has to be measured where sectors
      share a carrier at similar strength (the Securcube drive). Ideas if it stays MIB-only: 3 acquisitions per extra cell
      (the first cell has 4), PSR threshold 2.4.

78. **RSRP calibration, 4G and 5G** (2026-12-23). Decision 76 found the 4G RSRP 26-40 dB above the Securcube's, with an
    error that grew with the channel width (5 / 10 / 20 MHz: +26 / +32 / +39 dB, ~6-7 dB per doubling = `20*log10`
    of the FFT size, because srsRAN takes the RSRP after an unnormalised FFT), and the 5G one off by +13 dB (n28) and
    -8 dB (n78). Now, at recording time only (the raw value is not kept; readings saved before this have
    `rsrp_cal` NULL):
    - **4G** (`lte_sib_decoder` readings; srsue's are untouched): `parse_save_sib.py` takes the width term
      `20*log10(N_fft/1024)` out (N_fft from the PRB of the "Found Cell" line: 128 ... 2048) and adds the per-band
      offset of `vol/helpers/rsrp_offsets_lte.json` (`readings_db.calibrate_lte_rsrp`). Bands without an entry stay raw.
    - **5G**: `vol/helpers/rsrp_offsets_nr.json` (the mechanism of decision 67) is filled in; n1 has no entry.
    - New column `rsrp_cal` (1 = corrected; migrated on open). The web app shows no mark yet.
    - Offsets: median over readings of the same cell within 60 s of the Securcube (median distance between the two
      positions 140 m), only with the Securcube at -85 dBm or stronger (weaker ones read too high, see below), negated:
      B20 -31.7 (69 readings), B8 -27.1 (52), B3 -27.3 (25), B1 -21.2 (20), **B7 -20.2 (10 readings only)**, n28 -9.0
      (21), **n78 +15.0 (9 readings; +7.6 with all 39)**. Measured on ONE drive, with this antenna, these gains
      (15 below 1 GHz, 40 above; 5G 15 / 40 / 50) and RX1: change them and the offsets change (see Gain and antennas).
    - **What it does and does not fix** (checked on the same data it was measured on, so only the strong readings are a
      fair test): for cells at -85 dBm or stronger the median difference is now 0 (it was +25 to +40), the typical
      error 5-7 dB. The scatter stays at ~10 dB (two instruments, a moving car, a different time). Weaker cells
      still read 5-12 dB too high (the CellCensus value includes the noise floor; regression slope 0.2-0.4): a noise
      subtraction is not done. GSM is not touched (it is a carrier RSSI, not an RSRP: GSM-900 about -21 dB and DCS about
      -29 dB against the Securcube's value).
    - **On-air test (VM, same day)**: 12 LTE readings, all `rsrp_cal` = 1, measured within -1.4..+0.9 dB of the formula
      (raw value - width term + band offset) for 10 of them, +3.5 / +3.7 for two (one with a single earlier value). 5G: 154570
      (n28) `rsrp_cal` = 1, n1 NULL, n78 weak (SNR -18, no SIB1): the -9 / +15 values are NOT verified on the same cell yet.
    - **Bug found by that test (from decision 77)**: the persistent decoder's `.cfg` became `1|bladeRF||-r 30.72e6|-N 3`, and
      `nr_scan.decoder_rate_ok()` and `gsm_scan.py` read the LAST field as the rate, so `nr_scan.py` refused to run ("does not
      run at 30.72 MSPS") after an LTE scan with `-P`. Both now take the value of the `-r` option wherever it sits
      (`gsm_scan.parse_decoder_rate`).
    - **Second on-air test (after the fix)**: LTE with `-P`, then `nr_scan.py` (exit 0, 41 s) and `gsm_scan.py` (exit 0, 12 s, 27
      cells) both use the open decoder; 0 radio errors; 9 LTE readings all `rsrp_cal` = 1. The n78 offset is still NOT
      validated: the only n78 cell seen read -129 dBm at SNR -22 dB (it was -110..-121 raw before), too weak for the
      RSRP to mean much. Validate it on a strong n78 cell.
    - **Next**: a second drive to validate the offsets on data they were not fitted on (and fill B7, n78 and n1),
      then noise subtraction. Cloud tests: the correction on fake decoder logs (B20 50 PRB -30 -> -61.7;
      B3 100 PRB -20 -> -53.3; srsue untouched), the column migration of an older database.

79. **5G: further cells per carrier searched per N_id_2, with the window fallback** (2026-12-23). The drive
    (decision 76) gave 1.2 cells per 5G carrier against the Securcube's 2.6, although `nr_ssb_scan -m` existed
    (decision 67). *Measured first* (VM, home, 2 full lists `--sib1 --keep`, 24 captures, offline with thresholds 0.1 / 0.2 /
    0.3): no second cell on any carrier at any threshold, the same PCIs in both runs (no cells alternating), only
    the SIB1 of one cell and the detection of one weak n78 cell varied. Lowering the PBCH threshold added one cell
    without SIB1. All carriers were weak there (best SNR about -1 dB), so this place cannot tell whether a second
    cell was there to be seen; the answer needs the drive. *Changed* (two weaknesses seen in the code, not proven on air):
    the further-cell search ran once over the whole capture and stopped at the first failure (`break`), and
    a failed PBCH CRC reports nothing (not even the N_id_2 of the peak), so one failing peak hid the other N_id_2 as
    well. Now each of the two remaining N_id_2 is searched on its own (`nid2_exclude` = the other two), each with the
    20 ms window fallback the first search has (at most 6 windows, the SSB repeats every 20 ms; a failing carrier costs
    at most 2 x (1 + 6) searches). Cloud-tested on the synthetic two-cell capture (PCI 500 + 501, 15.36 MSPS, plain and
    padded with noise to 1.3 s): same cells as before, not slower (1.6 s vs 2.1 s for 1.3 s). Cells with the same PCI mod 3
    stay invisible (the next step would be to subtract the first cell's SSB). Image rebuild needed; on-air check:
    `nr_scan.py --sib1` on the list at a place with several 5G sectors, compare cells per carrier with the previous
    image. Only cells with SIB1 count as success (the user's choice).
    **On air (VM, home, same day, after the rebuild)**: 0 further cells (as before), 1.0 cells per carrier, 0 errors, 2 full
    lists `--sib1` in 30 s and 27 s (27 s and 75 s before: no slowdown), SIB1 on 2 and 3 of the 3 and 4 cells (3 and 2 before:
    it varies per run). The captures of the first measurement were lost (the image rebuild recreated the container), so there is
    no A/B on the same captures. The new search is therefore only shown to be harmless; it has to be tried at a place with
    several 5G sectors (the drive, with `--keep`).

80. **5G: n38 (516970) and n7 (528030) in the list** (2026-12-23). The Securcube comparison (decision 76) saw both
    carriers in 9 and 6 measurements and CellCensus found 0 of them, because they were not in
    `vol/helpers/earfcns/nr_portugal.txt` (2584.85 and 2640.15 MHz, 2.6 GHz; both on the synchronisation raster for
    below 3 GHz: 1.2 MHz x 2154 + 50 kHz and 1.2 MHz x 2200 + 150 kHz). Changes in `nr_scan.py`: the band table got
    n38 (2570-2620 MHz) and, **before n41**, n7 (the table is first-match-wins and both lie inside n41's 2496-2690, so
    they would have been called n41); `nr_ssb_scan` gets `-d tdd` on TDD bands (n38/n40/n41/n77/n78), because it only
    assumes TDD above 3 GHz (for the 15 kHz SSB pattern of srsRAN this makes no difference to the candidate positions,
    it is set for correctness). Each takes its own capture (55 MHz apart), gain 40, 15 kHz SCS; +2 captures per run
    (about +4-8 s). No RSRP offset for n38/n7 yet (uncalibrated, like n1). Cloud-checked: band and gain of both
    ARFCNs, the capture plan (`--dry-run`), the list parser. Not run on air: first check
    `python3 scripts/nr_scan.py --arfcns 516970,528030 --sib1` (need the 2.6 GHz antenna range of the Cisco ones: if the SSB is
    at the noise floor at home that does not prove much, the drive does).
    **On air (VM, home, same day)**: both ARFCN run without errors (17 s for the two with `--si`, the capture plan
    and `-d tdd` on n38 as intended) but there is no cell on either at this place (offline on fresh captures,
    thresholds 0.2 and 0.1: nothing), so the band saved in the database (n38 / n7, not n41) was only checked in code.
    Whole list (14 ARFCN): 32 s (27-30 s before), same cells on the other carriers; the first further cell of the
    new per-N_id_2 search showed up (one carrier, MIB only, no SIB1, not counted). `nr_ssb_scan -v` says nothing about the
    best PSS peak of a failed search (level/SNR): a diagnostic line would help the next time.

81. **Correction of decision 76: the LTE carriers "that fail" were a comparison artefact** (2026-12-23). Decision 76
    reported LTE carrier recall 87 % and three carriers that often give nothing (6400 and 3625 about 35 %, 300
    about 29 %), and NR 71 %. The comparison keyed a carrier by operator x channel. In shared networks the Securcube
    reports one cell twice (the same E-UTRAN cell identity under PLMN 268-01 and 268-03, same time and level) while
    CellCensus keeps one reading with the first PLMN in the CGI (all PLMNs are in `plmns`). Every one of the "missed" rows on
    6400, 3625, 300 and 1500 was such a duplicate: its cell identity was also reported under 01 and CellCensus had that
    carrier under 01 at that time (48/48, 61/61, 23/23, 8/8). *Recomputed* (same data, each cell once, carrier = EARFCN /
    NR-ARFCN, cell = identity, 60 s): **LTE carriers 99 % (100 % at -85 dBm or stronger; every carrier 91-100 %), LTE
    cells 68 % (67 % strong); NR carriers 83 % (89 % strong; 516970 and 528030, 0 %, were not in the list then, see
    decision 80), NR cells 33 %.** GSM recomputed afterwards (by ARFCN, +-30 s): **69 %** of the Securcube's 2G
    carriers (65 % with BSIC), 60-82 % at every Securcube RSSI level (no dependence on the level), GSM900 72 % / DCS1800 61 %; per scan CellCensus sees a
    median of 28 ARFCNs and the Securcube 12 in the same window, so the gap looks like time/position mismatch (a car at
    90 km/h moves 375 m in 15 s), not a clear decoder fault: confirm with kept captures on the next drive. So there is **no LTE sync or capture-window problem to investigate**; what is left is the cell
    level (68 %: the Securcube sees about two cells per carrier, CellCensus now up to 3, decision 77). The report in `notes/` (not
    in git) was regenerated with the corrected figures. *Decided (user, 2026-12-23): no reading per PLMN.* A shared cell stays one reading and the
    operators are shown in the existing PLMNs column (web app table, the Details panel and `plmns` in the database; the CGI
    column carries the first PLMN). Checked in the Securcube data: a cell announced under 268-01 and 268-03 has the same ECI, TAC,
    PCI and EARFCN under both (1672 of 1672 simultaneous pairs; 134 of 1033 LTE identities appear under both PLMNs, 197 only
    under 01, 171 only under 03; no NR cell under both), which is what one SIB1 with one cell identity and one TAC and a list of PLMNs gives. GSM has
    no such duplicates (one PLMN per BCCH). To compare with a Securcube export row by row, collapse its rows by
    (cell identity, time) first.

82. **RSRP noise subtraction, 4G** (2026-12-23). Decision 78 left weak cells reading too high (regression slope against
    the Securcube 0.2-0.4; CellCensus floor about -84 dBm raw against -132 for the Securcube). Cause: srsRAN's `rsrp` is
    the mean power of the received CRS pilots, `|h + n|^2`, so the noise power per RE is inside it; a cell below the noise
    floor reads about the floor. *Change* (`lte_sib_decoder`): the 20 per-subframe measurements are averaged in linear power
    (they were averaged in dB) together with the channel estimator's `noise_estimate`, and
    `RSRP = mean(rsrp) - k * mean(noise_estimate)` with `k = 1.25` (option `-k`, `-k 0` = the old raw value). Why 1.25:
    srsRAN estimates the noise as the residual of a pilot against the mean of itself and its four neighbours, which for
    white noise is 0.8 x the noise power per RE. **Checked on synthetic pilots** (`worker/sib_decoder/chest_noise_check.cc`,
    srsRAN's own CRS generator + known Gaussian noise, 20 subframes per point): the estimate is 0.80 x the true noise at every
    SNR from +30 to -12 dB, the raw RSRP is high by 0.2 dB at 12 dB SNR, 1.0 dB at 6 dB, 3.0 dB at 0 dB, 6.9 dB at -6 dB and
    12.3 dB at -12 dB, and the corrected value is within 0.2 dB of the truth down to -9 dB SNR (-0.7 dB at -12). With a two-tap
    channel the noise estimate is inflated at high SNR (6x at 30 dB) but it is then negligible against the signal;
    at 3 dB or less the correction stays within 0.2 dB. *When there is nothing to report*: if the corrected power is not
    positive or is below half the noise (SNR < -3 dB) the decoder prints **no RSRP line** (the reading keeps PCI/MIB, like a
    cell without SIB1; the user's choice). The `[powermeasure]` line now also carries the pilot `snr` (dB) the subtraction
    used; `parse_save_sib.py` ignores it. The per-band offsets of decision 78 were measured on strong cells (Securcube -85 dBm or
    stronger), where the noise is negligible, so they stay. *NR*: its RSRP is the squared coherent mean of the PSS/SSS
    over 127 + 127 REs, so the noise only adds `sigma^2/127`: nothing to subtract (it is the fading and CFO that make it read
    low). *Not done*: 2G (a carrier RSSI includes the noise by definition), recalibrating the offsets with weak cells. **Test on air**
    (VM): the same list twice, `-k 0` and default (`lte_sib_decoder -k`; `sib-scan.sh` has no option yet, use `lte_sib_decoder`
    directly or the persistent decoder cfg): strong cells must not move (< 0.5 dB), weak ones drop and the weakest lose the
    RSRP; then the second drive against the Securcube (the slope should go from 0.2-0.4 towards 1). Image rebuild needed.
    **On air (VM, same day): it does NOT behave as on synthetic pilots, so the default is now `-k 0` (the raw value, as before; `-k 1.25` stays
    as an experiment).** 10 EARFCN, 3 repetitions each, `-k 0` against `-k 1.25`: the corrected value left half the measurements without
    RSRP (15 of 30, one of them a strong cell) and was 1.3-5 dB lower even on the strongest cells (6200: -36.6 raw, -39.4 corrected, pilot
    "SNR" 1.9 dB for a cell at -36 dBm, which cannot be right); weak cells -4 to -5 dB. Reason (not yet proven): srsRAN's noise estimate is the
    residual of a pilot against its time/frequency neighbours, so anything that changes the channel between pilots (residual CFO
    rotation between the pilot symbols, timing error, multipath) counts as noise; it was exact on a static synthetic channel (0.80 x the noise
    at every SNR) but not on air. The VM suggested checking it against a clean noise measure (empty resource elements). *Next, if the user
    wants it*: estimate the noise from the **guard bins** of the OFDM symbol (the FFT bins outside the occupied subcarriers, which hold only noise),
    which does not depend on the channel at all; it needs the FFT scale of `srsran_ofdm_rx` matched (testable in the cloud) and a check
    that the decimation / analogue filter does not shape those bins. Until then LTE RSRP of weak cells stays high (decision 78).

### Known limitations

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

## License

AGPL-3.0, see [LICENSE](LICENSE). Based on
[godfuzz3r/lte-sib-parser](https://github.com/godfuzz3r/lte-sib-parser) and
[srsRAN_4G](https://github.com/srsran/srsRAN_4G).
