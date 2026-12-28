# 5G NR (bladeRF only)

`vol/scripts/nr_scan.py` finds 5G NR cells (FR1) and decodes their broadcast system information:
**SSB → PCI, RSRP, MIB → SIB1 (PLMN, TAC, NR cell identity) → SIB2-5** (what the "5G-SIB" surveys of
commercial drive-test units show). Nothing is transmitted. One reading per cell in the
[readings database](database.md): `rat = 'NR'`, the SSB's NR-ARFCN in `earfcn`, PCI in `pci`, NCI in
`cell_id` (gNB ID = NCI >> 12), MIB and SIB1-SIB5 as JSON.

Needs a **bladeRF** at 30.72 MSPS: an n78 SSB is 7.2 MHz wide and its CORESET0 can be much wider, beyond a
HackRF. It was built in three phases (decisions [63](DECISIONS.md), [64](DECISIONS.md), 66-69).

## Use

- **Web app**: mode *5G only (NR, bladeRF)*, or tick **Also 5G** to run it after the LTE (and 2G) steps.
  Runs `nr_scan.py --si` on the known list plus every carrier already read. Tech column badge **5G**, bands
  as `n78`, `n28`, ... (see [web app](webapp.md)). With 5G ticked the bladeRF uses RX1 only.
- **Command line** (inside the container, bladeRF connected):
  ```bash
  python3 scripts/nr_scan.py --dry-run                         # the capture plan
  python3 scripts/nr_scan.py --arfcns 641376 -R /tmp/nr.sqlite # one carrier: MIB
  python3 scripts/nr_scan.py --sib1 -R /tmp/nr.sqlite          # + SIB1 (0.34 s capture per SSB)
  python3 scripts/nr_scan.py --si   -R /tmp/nr.sqlite          # + SIB2-5 (1.3 s capture per SSB)
  ```
  Useful options: `--gain` (default 15 below 1 GHz, 40 up to 3 GHz, 50 above), `--ppm`, `--si-secs`,
  `--no-long` / `--long-secs` / `--long-min` (long recapture for SIBs that did not fit in `--si-secs`, decision 69),
  `--no-neighbours` (do not follow SIB4), `--single` (only the strongest cell per carrier),
  `--keep DIR` (keep the captures for offline experiments: 5G is ~0.5 GB per cycle with `--sib1`, >2 GB with
  `--si`, so only for a few cycles, never for a whole drive), `--file F --arfcn N --center HZ` (analyse a capture).
- **Seed list**: `vol/helpers/earfcns/nr_portugal.txt` (SSB NR-ARFCN of n28, n3, n1, n78, n38, n7). Learned
  NR-ARFCNs (any carrier that gave an `NR` reading) and the SIB4 neighbours of decoded cells are checked too.
  Full GSCN raster sweep: not done.

## How it works

1. One 30.72 MSPS capture per group of SSBs within ~20-25 MHz (one `bladeRF-cli` session, or the open
   persistent `lte_sib_decoder` with `rec`).
2. `nr_ssb_scan` (`worker/sib_decoder/`, built in the image) runs srsRAN's `srsran_ssb_search`: PCI, SSB index,
   RSRP/EPRE, SNR, CFO and the PBCH MIB. Weak cells: PBCH DMRS threshold 0.2 and a 20 ms window fallback.
3. `-1` (`nr_sib1.h`): CORESET0 (TS 38.213 tables 13-1/13-4) and SearchSpace0 timing (13-11), PDCCH with SI-RNTI
   (DCI 1_0), PDSCH, srsRAN's `rrc_nr` ASN.1 → SIB1. `-2`: the same geometry for every SS0 occasion → SI
   messages → SIB2-5.
4. Further cells per carrier (`-m`, one search per remaining N_id_2) and SIB4 neighbour rounds (up to 3).
5. RSRP: PSS/SSS correlation, coherent over 127+127 resource elements, so noise barely biases it; per-band
   offsets in `vol/helpers/rsrp_offsets_nr.json` (n28 -9 dB, n78 +15 dB, from one drive against another scanner).

## Results and limits

- Tested on air (VM + bladeRF): a known list of 14 carriers in ~32 s (MIB only); `--si` ~62 s for the list, every
  cell with SIB1 got every announced SIB2-5. On a ~190 km drive 83 % of the carriers seen by a commercial scanner
  were found (89 % when strong), 33 % of its individual cells (it lists ~2.6 cells per carrier, we find one per
  N_id_2 that is strong enough; decision 81).
- Since decision 93 the captures of a list are analysed in parallel (one per core) after recording: `--si` on the
  14 carriers took 65 s instead of 112 s in the VM, with a long recapture included.
- A second cell on the same carrier is rarely decodable: most carriers are weak and cells with the same PCI mod 3
  collide (subtracting the first SSB is not done).
- Not done: SI search spaces outside CORESET0, SI periods beyond the capture length, NR in FR2, SA-only: NSA-only
  carriers have no SIB1.
- n78 at 30 kHz SCS was validated on air only; 15 kHz SIB1 also on srsRAN's reference capture
  (`nr_sib1_selftest`).
