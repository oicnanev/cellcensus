# SDRs: usage and tuning

Which SDR does what, and how to set gain and antennas. For 4G; 2G and 5G notes are in [2G](gsm.md) and [5G NR](nr-5g.md).

## HackRF usage

The HackRF One works through soapy, with some limits:

- **Max 20 MSPS**: SIBs can be decoded from cells up to 10 MHz (15.36 MSPS).
  15/20 MHz cells are found by the sweep and srsue may decode their MIB, but
  it cannot follow them to read SIBs.
- **Clock error**: HackRF crystals can be ~20 ppm off (16 kHz at 800 MHz,
  38 kHz at 1.9 GHz), beyond what srsRAN's cell search tolerates (a few kHz).
  Pass `-p <ppm>`, or `-p auto` to measure it on the band's cells.
- **cell_search is unreliable** with a HackRF (see [decisions](DECISIONS.md#changes-and-design-decisions)):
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
