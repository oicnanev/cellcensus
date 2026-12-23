/*
 * nr_ssb_scan: 5G NR cell search on a recorded baseband file. Phase 1 of the NR support:
 * SSB search (PSS/SSS) -> PCI, PBCH -> real MIB (SFN, SSB subcarrier offset, CORESET0 /
 * SearchSpace0 indices, ...), plus RSRP / SNR / CFO of the SSB. One JSON line on stdout.
 *
 * The file comes from the SDR (bladeRF-cli "rx config file=... format=bin" or the
 * lte_sib_decoder "rec" command: interleaved int16 I/Q, full scale 2048) or from srsRAN's own
 * test captures (--cf32). Keeping the capture apart from the analysis lets the analysis be
 * tested offline, and the SDR is opened once for all the carriers (opening a bladeRF in the
 * VM is what makes it drop off the USB bus).
 *
 * With -1 (phase 2) it goes on to SIB1: CORESET0 / SearchSpace0 from the MIB, PDCCH (SI-RNTI), PDSCH and the
 * ASN.1 decoding, in nr_sib1.h. The capture should be centred on the SSB so CORESET0 fits in it.
 *
 * Built on libsrsran_phy (srsran_ssb_*), no RF code here.
 *
 *   nr_ssb_scan -i FILE -r SRATE -f CENTER_HZ (-F SSB_HZ | -a NR_ARFCN) [options]
 *
 * Exit code: 0 cell found (PBCH CRC ok), 2 no cell, 1 error.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <getopt.h>
#include <string>
#include <functional>
#include <utility>
#include <vector>

#include "nr_sib1.h"
#include "srsran/srsran.h"

struct args_t {
  std::string file;
  std::string fmt         = "sc16"; // sc16: int16 I/Q, full scale 2048 (bladeRF); cf32: float I/Q
  double      srate       = 30.72e6;
  double      center      = NAN;
  double      ssb_freq    = NAN;
  long        nr_arfcn    = -1;
  int         scs_khz     = 0;      // 0: from the frequency (< 3 GHz 15 kHz case A FDD, else 30 kHz case C TDD)
  std::string duplex      = "";     // tdd / fdd, default from the frequency
  long        nof_samples = 0;      // 0: whole file
  long        skip        = 0;      // samples to drop at the start (the SDR is still settling after a retune)
  double      gain        = NAN;    // RX gain used for the capture (dB), for the RSRP in dBm
  double      gain_offset = 62;     // same convention as lte_sib_decoder (srsue's phy.rx_gain_offset)
  bool        verbose     = false;  // -v: SIB1 attempts on stderr
  bool        multi       = false;  // -m: also look for a second cell on the carrier (another N_id_2)
  bool        si_test     = false;  // -T (self-test): the SI pass accepts the SIB1 itself
  bool        si          = false;  // -2: SIB1 and then the SI messages (SIB2-5...) of the whole capture
  bool        sib1        = false;  // -1: also decode SIB1
  double      min_corr    = 0.2;    // PBCH DMRS correlation threshold (srsRAN default 0.5; the PBCH CRC rejects false alarms)
};

static void usage(const char* prog)
{
  printf("usage: %s -i FILE -r SRATE -f CENTER_HZ (-F SSB_HZ | -a NR_ARFCN) [options]\n"
         "  -i FILE     baseband capture\n"
         "  -x FMT      sc16 (default, int16 I/Q, full scale 2048) or cf32 (float I/Q)\n"
         "  -r HZ       sample rate of the file (default 30.72e6)\n"
         "  -f HZ       RF centre frequency of the capture\n"
         "  -F HZ       SSB centre frequency (GSCN raster)\n"
         "  -a ARFCN    SSB as an NR-ARFCN (e.g. 641376 = 3620.64 MHz); sets -F\n"
         "  -s KHZ      SSB subcarrier spacing 15 or 30 (default: 15 below 3 GHz, 30 above)\n"
         "  -d MODE     tdd or fdd (default: fdd below 3 GHz, tdd above)\n"
         "  -n N        use only the first N samples (after -k)\n"
         "  -k N        skip the first N samples (settling after a retune)\n"
         "  -g DB       RX gain of the capture: adds an RSRP in dBm (rsrp_dbm), with -O\n"
         "  -O DB       gain offset for rsrp_dbm (default 62, as lte_sib_decoder)\n"
         "  -t X        PBCH DMRS correlation threshold (default 0.2, srsRAN's is 0.5)\n"
         "  -m          after the strongest cell, search again without its N_id_2: a second cell (\"others\") of the carrier\n"
         "  -v          with -1: print every SIB1 attempt (slot, PDCCH DMRS correlation) on stderr\n"
         "  -2          -1 plus the other SI messages (SIB2, 3, 4, 5...): the capture must span the SI periods\n"
         "  -1          also decode SIB1 (phase 2): needs a capture centred on the SSB\n",
         prog);
}

// 3GPP TS 38.104 5.4.2.1: NR-ARFCN <-> frequency (global raster)
static double nr_arfcn_to_hz(long n)
{
  if (n < 600000) {
    return n * 5e3;
  }
  if (n < 2016667) {
    return 3000e6 + (n - 600000) * 15e3;
  }
  return 24250.08e6 + (n - 2016667) * 60e3;
}

static bool parse_args(args_t& a, int argc, char** argv)
{
  int opt;
  while ((opt = getopt(argc, argv, "i:x:r:f:F:a:s:d:n:k:g:O:t:12Tmvh")) != -1) {
    switch (opt) {
      case 'i': a.file = optarg; break;
      case 'x': a.fmt = optarg; break;
      case 'r': a.srate = atof(optarg); break;
      case 'f': a.center = atof(optarg); break;
      case 'F': a.ssb_freq = atof(optarg); break;
      case 'a': a.nr_arfcn = atol(optarg); break;
      case 's': a.scs_khz = atoi(optarg); break;
      case 'd': a.duplex = optarg; break;
      case 'n': a.nof_samples = atol(optarg); break;
      case 'k': a.skip = atol(optarg); break;
      case 'g': a.gain = atof(optarg); break;
      case 'O': a.gain_offset = atof(optarg); break;
      case 't': a.min_corr = atof(optarg); break;
      case '1': a.sib1 = true; break;
      case '2': a.sib1 = a.si = true; break;
      case 'T': a.si_test = true; break;
      case 'm': a.multi = true; break;
      case 'v': a.verbose = true; break;
      default: return false;
    }
  }
  if (a.nr_arfcn >= 0) {
    a.ssb_freq = nr_arfcn_to_hz(a.nr_arfcn);
  }
  return !a.file.empty() && std::isnormal(a.center) && std::isnormal(a.ssb_freq) && (a.fmt == "sc16" || a.fmt == "cf32");
}

static std::vector<cf_t> read_file(const args_t& a)
{
  std::vector<cf_t> out;
  FILE*             f = fopen(a.file.c_str(), "rb");
  if (!f) {
    return out;
  }
  const size_t chunk = 1 << 16;
  if (a.skip > 0) {
    fseek(f, a.skip * (a.fmt == "cf32" ? sizeof(cf_t) : 2 * sizeof(int16_t)), SEEK_SET);
  }
  if (a.fmt == "cf32") {
    std::vector<cf_t> tmp(chunk);
    size_t            n;
    while ((n = fread(tmp.data(), sizeof(cf_t), chunk, f)) > 0) {
      out.insert(out.end(), tmp.begin(), tmp.begin() + n);
      if (a.nof_samples > 0 && (long)out.size() >= a.nof_samples) {
        break;
      }
    }
  } else {
    std::vector<int16_t> tmp(2 * chunk);
    size_t               n;
    while ((n = fread(tmp.data(), 2 * sizeof(int16_t), chunk, f)) > 0) {
      for (size_t k = 0; k < n; k++) {
        cf_t v;
        __real__ v = tmp[2 * k] / 2048.0f;
        __imag__ v = tmp[2 * k + 1] / 2048.0f;
        out.push_back(v);
      }
      if (a.nof_samples > 0 && (long)out.size() >= a.nof_samples) {
        break;
      }
    }
  }
  fclose(f);
  if (a.nof_samples > 0 && (long)out.size() > a.nof_samples) {
    out.resize(a.nof_samples);
  }
  return out;
}

int main(int argc, char** argv)
{
  args_t a;
  if (!parse_args(a, argc, argv)) {
    usage(argv[0]);
    return 1;
  }
  const bool low = a.ssb_freq < 3e9;
  if (a.scs_khz == 0) {
    a.scs_khz = low ? 15 : 30;
  }
  if (a.duplex.empty()) {
    a.duplex = low ? "fdd" : "tdd";
  }
  // SSB occupies 20 resource blocks: 240 subcarriers
  const double ssb_bw = 240.0 * a.scs_khz * 1e3;
  if (std::fabs(a.ssb_freq - a.center) + ssb_bw / 2 > 0.45 * a.srate) {
    fprintf(stderr, "the SSB (%.3f MHz, %.1f MHz wide) does not fit the capture (%.3f MHz, %.2f MSPS)\n",
            a.ssb_freq / 1e6, ssb_bw / 1e6, a.center / 1e6, a.srate / 1e6);
    return 1;
  }

  std::vector<cf_t> samples = read_file(a);
  if (samples.size() < a.srate * 0.010) {
    fprintf(stderr, "capture too short (%zu samples, at least 10 ms needed)\n", samples.size());
    return 1;
  }

  // srsRAN wants the SSB an integer number of subcarriers from the centre. Below 3 GHz the SSB raster
  // (1.2 MHz * N + 50 kHz * M) does not fall on a 15 kHz grid, so rotate the capture by the residual
  // (at most half a subcarrier): the SSB then sits on the grid and the CFO that is measured is the SDR's own
  {
    const double scs      = a.scs_khz * 1e3;
    const double offset   = a.ssb_freq - a.center;
    const double residual = offset - std::round(offset / scs) * scs;
    if (std::fabs(residual) > 1.0) {
      const double w = -2.0 * M_PI * residual / a.srate;
      cf_t         rot;
      __real__ rot = (float)std::cos(w);
      __imag__ rot = (float)std::sin(w);
      cf_t   ph    = 1.0f;
      for (size_t k = 0; k < samples.size(); k++) {
        samples[k] *= ph;
        ph *= rot;
        if ((k & 0xffff) == 0xffff) {
          ph /= std::sqrt(__real__ ph * __real__ ph + __imag__ ph * __imag__ ph); // keep the phasor on the unit circle
        }
      }
      // content at f now sits at f - centre - residual: the capture is centred on centre + residual. Keep the true
      // SSB frequency and move the centre (srsRAN's NR phase compensation uses both, a wrong one biases the CFO)
      a.center += residual;
    }
  }

  srsran_ssb_t      ssb      = {};
  srsran_ssb_args_t ssb_args = {};
  ssb_args.enable_decode     = true;
  ssb_args.enable_search     = true;
  ssb_args.pbch_dmrs_thr     = (float)a.min_corr;
  if (srsran_ssb_init(&ssb, &ssb_args) < SRSRAN_SUCCESS) {
    fprintf(stderr, "srsran_ssb_init failed\n");
    return 1;
  }
  srsran_ssb_cfg_t cfg = {};
  cfg.srate_hz         = a.srate;
  cfg.center_freq_hz   = a.center;
  cfg.ssb_freq_hz      = a.ssb_freq;
  cfg.scs              = a.scs_khz == 15 ? srsran_subcarrier_spacing_15kHz : srsran_subcarrier_spacing_30kHz;
  cfg.pattern          = a.scs_khz == 15 ? SRSRAN_SSB_PATTERN_A : SRSRAN_SSB_PATTERN_C;
  cfg.duplex_mode      = a.duplex == "tdd" ? SRSRAN_DUPLEX_MODE_TDD : SRSRAN_DUPLEX_MODE_FDD;
  if (srsran_ssb_set_cfg(&ssb, &cfg) < SRSRAN_SUCCESS) {
    fprintf(stderr, "srsran_ssb_set_cfg failed (sample rate %.2f MSPS not usable for %d kHz SCS?)\n", a.srate / 1e6,
            a.scs_khz);
    srsran_ssb_free(&ssb);
    return 1;
  }

  // The search keeps only the strongest PSS peak of the whole capture. A weak cell (SNR 0-3 dB, seen on
  // air) can lose to a noise or traffic peak, so when nothing decodes try every 20 ms window (the SSB
  // period) on its own, stepping 10 ms. Used for the strongest cell and for the further ones.
  auto search_all = [&](srsran_ssb_search_res_t& out, int max_windows) -> int {
    out     = {};
    int ret = srsran_ssb_search(&ssb, samples.data(), (uint32_t)samples.size(), &out);
    if (ret >= SRSRAN_SUCCESS && !out.pbch_msg.crc) {
      const size_t win  = (size_t)(0.020 * a.srate);
      const size_t step = (size_t)(0.010 * a.srate);
      int tried = 0;
      for (size_t off = 0; off + (size_t)(0.010 * a.srate) <= samples.size() && !out.pbch_msg.crc && tried < max_windows;
           off += step, tried++) {
        const size_t n = std::min(win, samples.size() - off);
        if (off == 0 && n == samples.size()) {
          break; // the capture is a single window: already tried
        }
        srsran_ssb_search_res_t r2 = {};
        if (srsran_ssb_search(&ssb, samples.data() + off, (uint32_t)n, &r2) >= SRSRAN_SUCCESS && r2.pbch_msg.crc) {
          out = r2;
          out.t_offset += (uint32_t)off;
        }
      }
    }
    return ret;
  };
  srsran_ssb_search_res_t res = {};
  int                     ret = search_all(res, 1 << 30);
  char                    head[160];
  int                     hn = snprintf(head, sizeof(head), "\"rat\":\"NR\",\"ssb_mhz\":%.3f", a.ssb_freq / 1e6);
  if (a.nr_arfcn >= 0) {
    snprintf(head + hn, sizeof(head) - hn, ",\"nr_arfcn\":%ld", a.nr_arfcn);
  }
  if (ret < SRSRAN_SUCCESS) {
    printf("{%s,\"found\":false,\"error\":\"search failed\"}\n", head);
    srsran_ssb_free(&ssb);
    return 1;
  }
  if (!res.pbch_msg.crc) {
    printf("{%s,\"found\":false}\n", head);
    srsran_ssb_free(&ssb);
    return 2;
  }

  srsran_mib_nr_t mib = {};
  if (srsran_pbch_msg_nr_mib_unpack(&res.pbch_msg, &mib) < SRSRAN_SUCCESS) {
    printf("{%s,\"found\":false,\"error\":\"MIB unpack failed\"}\n", head);
    srsran_ssb_free(&ssb);
    return 2;
  }

  // further cells on the carrier (cells of one site usually differ in PCI mod 3): one search per remaining N_id_2 on
  // its own, each with the 20 ms window fallback, so that a failing peak of one N_id_2 cannot hide the other
  // (at most 6 windows each: a long capture would cost seconds per carrier; the SSB repeats every 20 ms)
  // (the search keeps a single best peak over the allowed N_id_2 and reports nothing when its PBCH fails the CRC);
  // each is reported like the first, in "others"
  std::vector<std::pair<srsran_ssb_search_res_t, srsran_mib_nr_t> > others;
  if (a.multi) {
    for (uint32_t n2 = 0; n2 < 3; n2++) {
      if (n2 == res.N_id % 3) {
        continue;
      }
      ssb.nid2_exclude = 7U & ~(1U << n2);
      srsran_ssb_search_res_t r2 = {};
      if (search_all(r2, 6) < SRSRAN_SUCCESS || !r2.pbch_msg.crc) {
        continue;
      }
      srsran_mib_nr_t mib2 = {};
      if (srsran_pbch_msg_nr_mib_unpack(&r2.pbch_msg, &mib2) < SRSRAN_SUCCESS) {
        continue;
      }
      others.push_back(std::make_pair(r2, mib2));
    }
    ssb.nid2_exclude = 0;
  }

  std::function<void(const srsran_ssb_search_res_t&, const srsran_mib_nr_t&, bool)> emit;
  emit = [&](const srsran_ssb_search_res_t& res, const srsran_mib_nr_t& mib, bool primary) {
    const srsran_csi_trs_measurements_t& m = res.measurements;
    printf("{%s,\"found\":true,\"pci\":%u,\"ssb_idx\":%u,\"half_frame\":%d,"
           "\"rsrp_dbfs\":%.1f,\"epre_dbfs\":%.1f,\"snr_db\":%.1f,\"cfo_hz\":%.0f,\"t_offset\":%u",
           head, res.N_id, mib.ssb_idx, mib.hrf ? 1 : 0, m.rsrp_dB, m.epre_dB, m.snr_dB, m.cfo_hz, res.t_offset);
    if (std::isnormal(a.gain)) {
      // same convention as lte_sib_decoder: dBFS + 30 (srsRAN's dBm scale) - gain - gain_offset
      printf(",\"rsrp_dbm\":%.1f", m.rsrp_dB + 30.0 - a.gain - a.gain_offset);
    }
    printf(",\"mib\":{\"systemFrameNumber\":%u,\"ssbSubcarrierOffset\":%u,\"dmrsTypeAPosition\":\"pos%d\","
           "\"controlResourceSetZero\":%u,\"searchSpaceZero\":%u,\"subCarrierSpacingCommon\":\"%s\","
           "\"cellBarred\":%s,\"intraFreqReselection\":%s}",
           mib.sfn, mib.ssb_offset, mib.dmrs_typeA_pos == srsran_dmrs_sch_typeA_pos_3 ? 3 : 2, mib.coreset0_idx,
           mib.ss0_idx,
           (mib.scs_common == srsran_subcarrier_spacing_15kHz || mib.scs_common == srsran_subcarrier_spacing_60kHz)
               ? "scs15or60"
               : "scs30or120",
           mib.cell_barred ? "true" : "false", mib.intra_freq_reselection ? "true" : "false");
    if (a.sib1) {
      // SIB1 (phase 2). Geometry: the SSB gives the frame timing (t_offset = start of the CP of its first symbol),
      // the MIB gives CORESET0 / SearchSpace0 / k_SSB; see nr_sib1.h
      nr_sib1::In in;
      in.x           = samples.data();
      in.n           = samples.size();
      in.fs          = a.srate;
      in.centre_hz   = a.center;
      in.scs_ssb_khz = a.scs_khz;
      in.scs_c_khz   = mib.scs_common == srsran_subcarrier_spacing_15kHz ? 15 : 30;
      in.ssb_sc0_hz  = a.ssb_freq - 120.0 * a.scs_khz * 1e3;
      in.pci         = res.N_id;
      in.ssb_idx     = mib.ssb_idx;
      in.k_ssb       = mib.ssb_offset;
      in.cs0_idx     = mib.coreset0_idx;
      in.ss0_idx     = mib.ss0_idx;
      in.typeA_pos3  = mib.dmrs_typeA_pos == srsran_dmrs_sch_typeA_pos_3;
      in.sfn         = mib.sfn;
      in.cfo_hz      = m.cfo_hz;
      in.verbose     = a.verbose;
      in.si          = a.si;
      in.si_test     = a.si_test;
      in.frame_start = nr_sib1::frame_start_from_ssb(res.t_offset, ssb.l_first[mib.ssb_idx], mib.hrf, a.scs_khz, a.srate);
      nr_sib1::Out o;
      {
        nr_sib1::Decoder dec(in);
        dec.run(o);
      }
      // srsRAN's JSON writer leaves "{{" where a CHOICE (setup) has no name: make it valid JSON
      auto fixj = [](std::string j) {
        for (size_t p = 0; (p = j.find("{{", p)) != std::string::npos;) {
          j.replace(p, 2, "{\"setup\":{");
          p += 11;
        }
        return j;
      };
      if (o.ok) {
        std::string j = fixj(o.json);
        printf(",\"sib1\":{\"ok\":true,\"mcc\":\"%s\",\"mnc\":\"%s\",\"tac\":%s,\"nci\":%lld,\"gnb\":%lld,"
               "\"sfn\":%u,\"slot\":%u,\"geometry\":\"%s\",\"message\":%s}",
               o.mcc.c_str(), o.mnc.c_str(), o.tac >= 0 ? std::to_string(o.tac).c_str() : "null", (long long)o.nci, (long long)(o.nci >> 12), o.sfn, o.slot,
               o.geometry.c_str(), j.c_str());
        if (a.si) {
          printf(",\"si_sched\":[");
          for (size_t i = 0; i < o.si_sched.size(); i++) {
            printf("%s{\"periodicity_frames\":%u,\"broadcasting\":%s,\"sibs\":[", i ? "," : "", o.si_sched[i].periodicity,
                   o.si_sched[i].broadcasting ? "true" : "false");
            for (size_t j2 = 0; j2 < o.si_sched[i].sibs.size(); j2++) {
              printf("%s\"%s\"", j2 ? "," : "", o.si_sched[i].sibs[j2].c_str());
            }
            printf("]}");
          }
          printf("],\"si_window_slots\":%u,\"si_search_space\":%d,", o.si_win_slots, o.si_ss_id);
          if (o.si_ss.valid) {
            printf("\"si_ss\":{\"period\":%u,\"offset\":%u,\"duration\":%u,\"symbols\":%u,\"cand\":[%u,%u,%u,%u,%u]},", o.si_ss.period,
                   o.si_ss.offset, o.si_ss.duration, o.si_ss.symbols, o.si_ss.cand[0], o.si_ss.cand[1], o.si_ss.cand[2],
                   o.si_ss.cand[3], o.si_ss.cand[4]);
          }
          printf("\"si_tries\":%u,\"si\":[", o.si_tries);
          for (size_t i = 0; i < o.si.size(); i++) {
            printf("%s{\"sfn\":%u,\"slot\":%u,\"items\":[", i ? "," : "", o.si[i].sfn, o.si[i].slot);
            for (size_t j2 = 0; j2 < o.si[i].items.size(); j2++) {
              printf("%s%s", j2 ? "," : "", fixj(o.si[i].items[j2]).c_str());
            }
            printf("]}");
          }
          printf("]");
        }
      } else {
        printf(",\"sib1\":{\"ok\":false,\"why\":\"%s\",\"tries\":%u}", o.why.c_str(), o.tries);
      }
    }
  if (primary && !others.empty()) {
    printf(",\"others\":[");
    for (size_t i = 0; i < others.size(); i++) {
      if (i) {
        printf(",");
      }
      emit(others[i].first, others[i].second, false);
    }
    printf("]");
  }
  printf("}");
  };
  emit(res, mib, true);
  printf("\n");
  srsran_ssb_free(&ssb);
  return 0;

}
