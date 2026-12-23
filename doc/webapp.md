# Web app

A local web page to run scans and watch them live:

```bash
docker compose build              # once
docker compose up webapp          # Ctrl+C to stop
```
Open <http://localhost:8080>. The [screenshots](#screenshots) below show the main views; the list that follows
describes everything on the page.

## Screenshots

All pictures use fictitious data (test network 001-01, a made-up drive along the Lisbon riverfront), see
[Screenshots](#screenshots-for-the-docs).

**Map and table**: the route coloured by RSRP, one marker per place, the readings below:

![Map and table](webapp.png)

**Tracks**: every drive, with a star and a description:

![Tracks](webapp-tracks.png)

**Best cells**: click a place, get the strongest cells around it per operator and technology:

![Best cells](webapp-best.png)

**Summary**: totals, cells per operator and technology, readings per day, last scans:

![Summary](webapp-summary.png)

**Driving mode**: only the map and the numbers of the run in progress:

![Driving mode](webapp-drive.png)

## What the page shows

- **Scan form**: mode (sweep, cell_search, EARFCN list), band, device, gain,
  clock ppm (`auto` or a number), timeouts, SIB5 neighbours; **Run** / **Stop**.
  The **SDR** selector (HackRF One, bladeRF 2.0, Other) fills in device, device
  args, gains, `-t`/`-T` and the HackRF capture gain with the values measured
  for that SDR with a Cisco LTE antenna (see [Gain and antennas](sdrs.md#gain-and-antennas));
  every field stays editable and the choice is remembered. The mode and band
  are remembered too; a new browser starts on "Portugal (known EARFCNs, fast)".
  The band can also be a preset or a custom list, see [Several bands](#several-bands).
- **Activity**: the scan's live output, in a panel that opens like Known
  EARFCNs (closed by default; opening it jumps to the latest lines). The
  current task and EARFCN are always shown in the header.
- **Technology**: modes *2G only* / *5G only* and the boxes **Also 2G** / **Also 5G** run [2G](gsm.md) and
  [5G NR](nr-5g.md) after the LTE step; every reading has a **Tech** badge (5G, 4G, 2G), bands use the 3GPP
  notation of each system (`B20`, `n78`, `GSM900`) and there is a Technology filter (decisions 65, 66).
- **Operators** in the PLMNs column: a coloured badge per PLMN (268-01
  Vodafone, 268-02 DIGI, 268-03 NOS, 268-06 MEO; both for RAN sharing, e.g.
  `268-01 268-03`), with the code in its tooltip; any other PLMN (e.g. abroad)
  is shown as its code. The database and the CSV keep the codes. Logo files named by PLMN in
  `vol/webapp/static/logos/` (`268-01.svg`, `.png`, ...) replace the badges;
  they stay out of git (trademarks, public repository). Page only: nothing in
  the database, no effect on scanning.
- **GPS badge** in the header: green *GPS ±N m* while gpsd fixes arrive, amber *browser/manual position (not GPS)* when the
  readings use the browser or a map position, red *no position* or *GPS silent N s* (no gpsd fix for 10 s; the server falls
  back to the browser position after 30 s).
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
- **Resizable map**: drag the bar between the map and the table (double-click resets, ArrowUp/ArrowDown move it) to give
  one of them more room; the height is remembered in the browser. Hidden on phone-width screens.
- **Map**: your current position (with its accuracy; the map follows it, the **◎** button at the top left of the map turns following off/on, and dragging or scrolling the map turns it off; with `?view=` it starts off) and one marker per place
  where readings were made, coloured by the best RSRP there; click it for the
  list of cells.
- **Views** (tabs above the map): *Map and table* (the default), **Tracks**, **Best cells** and **Summary**.
  - **Tracks**: a track is consecutive scans with less than 10 min between them (so a "Repeat until Stop" drive is one track).
    Per track: start, duration, distance and mean/max speed (from the positions of the readings; steps more than 2 min or 5 km apart
    are left out), cells per technology, readings (and how many had no position). Star it and give it a description (kept in
    `vol/output/tracks_meta.json`, git-ignored). **Show on map** keeps only that track's readings in the table and the map (a chip
    above the table clears it) and zooms to its path.
  - **Best cells**: click a place on the little map (or *My position*), choose radius, cells per group and period: the cells with a
    reading inside the circle, grouped by operator and technology, ranked by their best RSRP, with the date, the distance, and the
    cell reselection priority of their own frequency (SIB3 for LTE, SIB2 for NR; GSM has none). *Details* opens the reading.
  - **Summary**: totals (readings, cells, carriers, scans, tracks, days), cells per operator and technology, readings per day and
    the last 10 scans with their duration.
- **Settings bar and driving mode**: **☰** (or the key `B`) hides or shows the Scan / Location bar, so the map and table get the
  whole width. **Drive** (key `D`, `Esc` leaves) hides the bar, tabs and table, makes the map fill the window and follow the GPS, and
  shows a panel over it: run state and stopwatch, the GPS badge, cells of this run per technology, the drive so far (distance,
  duration, max speed, cells; from the Tracks data, refreshed every 20 s) and a **Stop** button (asks to confirm). Start the run
  first, then press Drive.
- **Search and period** above the table: the box filters by any part of the technology, band, EARFCN, PCI, CGI, PLMN, TAC,
  eNB/gNB or cell ID (several words must all match, e.g. `5g n78 268-03`); 1h / 1d / 1w / All keep only readings made in that
  period. **Missing SIBs**: when a cell's SIB1 schedules SIBs that were not decoded the SIBs column says `missing 3 5` in amber
  (`✓` when all were), and the reading's detail shows the same; MIB and SIBs are tabs with a **Copy** button. Readings without
  a position say *no position*.
- **Map layers** (box at the top right of the map, remembered): *Places* (one marker per place, as before), *Route (by RSRP)*
  (the places in time order joined by segments coloured by the best RSRP of the place they lead to; not joined where two places are
  more than 2 min or 5 km apart) and *Heat map* (weight from the best RSRP per place, leaflet.heat from cdnjs). The **Legend**
  (bottom left, collapsible) gives the RSRP colours and the technology rings. The map shows what the table shows: the Scan,
  Technology, Search and period filters apply to it too, so filter to 5G only (or one drive with the period buttons) to see just that.
- **Readings table**: time, band, downlink frequency, bandwidth, EARFCN, PCI,
  CGI, PLMNs, TAC, eNB ID, cell ID, RSRP, decoded SIBs (or *detected only*) and
  location, updated live. GSM cells share the columns: ARFCN, BSIC, LAC and
  their SI messages. Click a column header to sort by it, click again to
  reverse (▲/▼); empty values always go last and the choice is remembered; filter by scan; click a row
  for every field and the full MIB/SIB contents.

## On a trip

1. Before leaving: pick the SDR, the band preset (for example *Portugal (known EARFCNs, fast)*), tick **Also 2G** /
   **Also 5G** if wanted and **Repeat until Stop**; check that the header badge says green **GPS ±N m**
   (amber means the position is the browser's or a manual one, not GPS).
2. **Run**, then press **Drive** (key `D`). The settings bar, tabs and table disappear, the map follows you and the panel
   over it shows the state, the stopwatch, the GPS badge and the cells found in this run per technology.
   Pressing **☰** (key `B`) instead only hides the settings bar and keeps the table.
3. **Stop** in the panel (it asks to confirm) ends the run; `Esc` leaves the driving mode and goes back to the page as it was.
4. At the end: **Tracks** shows the drive (distance, speed, cells; star it, name it), **Show on map** isolates it,
   **Best cells** ranks what was around a place, **Summary** has the totals. **Export CSV** saves the readings.

Only one scan runs at a time (the SDR can't be shared). The server is
`vol/webapp/server.py`, Python standard library only; live updates use
Server-Sent Events.

## Known EARFCNs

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

## Several bands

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

## Location

Each reading stores the position at the moment its first message was decoded,
from exactly one source, in this order:

1. **gpsd**, when its last 2D/3D fix is at most 30 s old (see
   [GPS receiver](install.md#gps-receiver-optional)); the reading keeps that fix's time;
2. otherwise the **browser's geolocation**, which on a laptop is Wi-Fi based
   (typically 20–100 m); the browser asks for permission first;
3. if that is missing or not good enough, **Correct on map** and click where you
   are: this manual position is kept until you press **Use browser** again.

While gpsd has a fix, the browser and map buttons are disabled. The source
(`gpsd`, `browser` or `manual`) and accuracy are saved with every reading.
Scans run from the command line use gpsd, or the last browser/map position if
the web app is running.

## Screenshots for the docs

A screenshot of real use shows CGIs, PCIs, TACs and your position, so the pictures in `doc/` come from a database of made-up
readings (decisions 31 and 90). To remake them (Node and Playwright needed on the machine that has a browser and network):

```bash
cd vol/webapp/demo
python3 make_demo_db.py /tmp/demo.sqlite /tmp/demo_tracks.json
python3 ../server.py --port 8081 --db /tmp/demo.sqlite --learned /tmp/demo_learned.json --tracks /tmp/demo_tracks.json &
node screenshots.js http://127.0.0.1:8081 ../../../doc
```
The times of the demo database are relative to the moment it is built, so build it right before taking the pictures. The GPS
badge and the "running" state of the driving-mode picture are set from the page (a demo server has no GPS and runs nothing).
Never put pictures of real readings in the repository.

## Security and privacy

- The server listens on `127.0.0.1` only: it can start the SDR, so it is not
  exposed to the network.
- Requests that change state must be JSON and addressed to `localhost`, so a
  web page open in another tab cannot start or stop scans (no CSRF, no DNS
  rebinding).
- Map tiles come from OpenStreetMap's servers, which therefore see which area
  the map shows. Everything else stays on your machine; `vol/output/` is
  ignored by git because readings reveal where they were made.

## Run at boot (systemd)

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
