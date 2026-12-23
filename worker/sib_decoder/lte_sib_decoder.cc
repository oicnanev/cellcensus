/*
 * lte_sib_decoder: find an LTE cell on a carrier and decode its MIB, SIB1 and SI
 * messages (SIB2..) directly with libsrsran's PHY, without running a whole UE
 * (srsue). The SDR is opened once and retuned per carrier: opening a bladeRF 2.0
 * takes ~7 s, decoding a carrier ~1 s.
 *
 * Output per carrier, in the format parse_save_sib.py reads from srsue:
 *   "Found Cell:  Mode=FDD, PCI=..., PRB=..., Ports=..., CP=..., CFO=... KHz"
 *   "... [I] Content: [{"BCCH-BCH-Message": ...}]"   (MIB, SIB1, SI messages)
 *   "... [I] \t[powermeasure]\t[{"rsrp":-80.1}]"
 *   "... [I] [decoder] done <status>"                 (last line)
 *
 * Modes:
 *   one carrier:  lte_sib_decoder -e 6200 -l /tmp/x.log [options]
 *   persistent:   lte_sib_decoder -s [options], then one line per carrier on stdin:
 *                   "<earfcn> <gain> <freq_offset_hz> <log_file>"
 *                 answered on stdout with "done <earfcn> <status>".
 *   status: sibs (every SIB announced in SIB1), sib1, mib, nocell, error.
 *
 * With -r the SDR stays at a fixed sample rate and lower rates are obtained by
 * FFT decimation (like srsue --rf.srate): sample-rate changes on a bladeRF 2.0
 * take seconds. Without -r the device rate is changed per phase.
 */
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fftw3.h>
#include <getopt.h>
#include <sys/select.h>
#include <unistd.h>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include <sys/time.h>

#include "srsran/asn1/rrc.h"
#include "srsran/phy/resampling/resampler.h"
#include "srsran/phy/rf/rf.h"
#include "srsran/srsran.h"
#include "srsran/srslog/srslog.h"

#define MAX_RX 2 // receive antennas: RX1, or RX1 + RX2 (diversity, combined by ue_dl)

static volatile bool go_exit = false;
static void          on_signal(int) { go_exit = true; }

struct args_t {
  int         earfcn      = -1;
  double      freq_offset = 0;
  float       gain        = 40;
  std::string dev_name    = "";
  std::string dev_args    = "";
  double      hw_srate    = 0;   // 0: change the device rate per phase
  float       search_s    = 3;   // cell search + MIB (cells show up within ~1 s; 2 s missed a strong one)
  float       sib1_s      = 1.5; // SIB1 after the MIB (sent every 20 ms; if the timing
                                 // lock is good it comes within ~0.2 s)
  float       carrier_s   = 12;  // total per carrier: new acquisitions while no SIB1
  float       si_s        = 6;   // cap on the wait for the next SI message (see si_wait)
  float       gain_offset = 62;  // srsue's phy.rx_gain_offset, so RSRP values compare
  float       noise_k     = 0.0f;  // -k: RSRP = pilot power - k * chest noise estimate (1.25 = 1 / 0.8 on white noise); 0 (default): raw. README 82: on air the estimate counts channel variation as noise, so it is off
  int         max_cells   = 3;   // -N: cells decoded per carrier (one per N_id_2 the search sees); 1: only the strongest
  std::string log_file    = "";
  bool        server      = false;
  bool        verbose     = false;
  uint32_t    nof_rx      = 1;   // -A 2: RX1 + RX2 (bladeRF), combined by ue_dl
  std::string daemon_prefix   = ""; // -D: serve <prefix>.in / <prefix>.out (FIFOs) instead of stdin/stdout
  double      idle_s          = 600; // -I: daemon exits after this long without a command
  bool        warmup          = false; // -w: only compute and save the FFT plans (no SDR)
};

static void usage(const char* prog)
{
  printf("usage: %s -e EARFCN [-l log] [options]   or   %s -s [options]\n"
         "  -e EARFCN   downlink EARFCN (one-carrier mode)\n"
         "  -s          persistent mode: read \"earfcn gain offset_hz logfile\" lines on stdin\n"
         "  -o HZ       frequency offset added when tuning (clock correction, one-carrier mode)\n"
         "  -g DB       RX gain (default 40, one-carrier mode)\n"
         "  -d NAME     RF device (bladeRF, soapy, UHD, ...; default: first found)\n"
         "  -a ARGS     RF device arguments\n"
         "  -r HZ       fixed hardware sample rate, decimated in software (e.g. 30.72e6)\n"
         "  -t S        cell search + MIB time limit (default 3)\n"
         "  -1 S        SIB1 wait after the MIB (default 1.5; up to 4 acquisitions per carrier)\n"
         "  -T S        longest wait for the next SI message (default 6; normally 3 periods of the slowest SI missing)\n"
         "  -l FILE     log file (default stdout, one-carrier mode)\n"
         "  -v          print each cell search attempt\n"
         "  -A N        receive antennas: 1 (RX1) or 2 (RX1 + RX2, diversity)\n"
         "  -k K        experimental: subtract K x the channel estimator's noise estimate from the RSRP (1.25 is exact for white\n"
         "              noise; default 0 = the raw pilot power, noise included). On air that estimate also counts channel variation\n"
         "              (README 82), so it takes too much off; no RSRP is reported when the signal is below half the noise.\n"
         "  -N N        cells decoded per carrier (default 3: the strongest and the other PSS groups the search saw; 1 = only the strongest)\n"
         "  -D PREFIX   daemon (implies -s): commands on PREFIX.in, answers on PREFIX.out (FIFOs),\n"
         "              pid in PREFIX.pid; commands also: hello, quit, rec <file> <hz> <s> <gain>\n"
         "  -I S        daemon: close the SDR and exit after S seconds without a command (default 600)\n"
         "  -w          compute and save the FFT plans for every bandwidth (no SDR), then exit: the\n"
         "              first carrier of each bandwidth otherwise spends 1-2 minutes planning on ARM64\n",
         prog, prog);
}

static void parse_args(args_t& a, int argc, char** argv)
{
  int opt;
  while ((opt = getopt(argc, argv, "e:so:g:d:a:r:t:1:T:l:vA:N:k:D:I:wh")) != -1) {
    switch (opt) {
      case 'e': a.earfcn = atoi(optarg); break;
      case 's': a.server = true; break;
      case 'o': a.freq_offset = atof(optarg); break;
      case 'g': a.gain = atof(optarg); break;
      case 'd': a.dev_name = optarg; break;
      case 'a': a.dev_args = optarg; break;
      case 'r': a.hw_srate = atof(optarg); break;
      case 't': a.search_s = atof(optarg); break;
      case '1': a.sib1_s = atof(optarg); break;
      case 'T': a.si_s = atof(optarg); break;
      case 'l': a.log_file = optarg; break;
      case 'v': a.verbose = true; break;
      case 'D': a.daemon_prefix = optarg; a.server = true; break;
      case 'I': a.idle_s = atof(optarg); break;
      case 'w': a.warmup = true; break;
      case 'A': a.nof_rx = std::min(std::max(atoi(optarg), 1), MAX_RX); break;
      case 'k': a.noise_k = std::max(0.0f, (float)atof(optarg)); break;
      case 'N': a.max_cells = std::min(std::max(atoi(optarg), 1), 3); break;
      default: usage(argv[0]); fflush(nullptr); _exit(opt == 'h' ? 0 : 1); // not exit(): see wisdom_save
    }
  }
  if (!a.server && a.earfcn < 0 && !a.warmup) {
    usage(argv[0]);
    fflush(nullptr); // stdout too: _exit does not flush
    _exit(1);
  }
}

static double now_s()
{
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  return tv.tv_sec + tv.tv_usec * 1e-6;
}

/* ---- log output in srsue's format ---- */
static void log_line(FILE* f, const char* tag, const std::string& text)
{
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  struct tm tm;
  localtime_r(&tv.tv_sec, &tm);
  char ts[32];
  strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm);
  fprintf(f, "%s.%06ld [%-7s] [I] %s\n", ts, (long)tv.tv_usec, tag, text.c_str());
  fflush(f);
}

template <class T>
static void log_content(FILE* f, const T& msg)
{
  asn1::json_writer jw;
  msg.to_json(jw);
  std::string s = jw.to_string();
  // same as srsue's rrc::log_rrc_message at info level
  s.erase(std::remove(s.begin(), s.end(), '\n'), s.end());
  s.erase(std::remove(s.begin(), s.end(), '\t'), s.end());
  s.erase(std::remove(s.begin(), s.end(), ' '), s.end());
  log_line(f, "RRC", "Content: " + s);
}

/* ---- RF reception with optional decimation ----
 * Samples come from the SDR, or from a capture in RAM (wide mode: several
 * carriers decoded from one capture). From RAM they are shifted in frequency
 * (carrier to baseband) before the decimation, and time is counted in samples. */
// FFT plans. srsRAN computes them with FFTW_MEASURE (1-2 minutes per bandwidth on
// ARM64) and writes them to ~/.srsran_fftwisdom when the process exits, but it does
// not read the file back into a process that never planned anything: any short-lived
// lte_sib_decoder (-h, a usage error) then overwrote the saved plans with an empty
// set, and a killed one never saved. So: read the file at start, merge and write it
// ourselves after planning and at the end.
static std::string wisdom_path()
{
  const char* home = getenv("HOME");
  return std::string(home ? home : "/root") + "/.srsran_fftwisdom";
}
static void wisdom_load()
{
  fftwf_import_wisdom_from_filename(wisdom_path().c_str()); // adds to what is in memory
}
static void wisdom_save()
{
  std::string tmp = wisdom_path() + ".tmp";
  wisdom_load(); // another process may have added plans meanwhile
  if (fftwf_export_wisdom_to_filename(tmp.c_str())) {
    rename(tmp.c_str(), wisdom_path().c_str());
  }
}

struct rx_t {
  srsran_rf_t            rf       = {};
  uint32_t               nof_rx   = 1;
  double                 hw_srate = 0; // fixed hardware rate, 0 if the device rate is changed
  uint32_t               ratio    = 1;
  srsran_resampler_fft_t dec[MAX_RX] = {};
  bool                   dec_init = false;
  cf_t*                  tmp[MAX_RX] = {};
  uint32_t               tmp_len  = 0;
  // capture in RAM
  bool     from_buf = false;
  cf_t*    buf[MAX_RX] = {};
  uint64_t buf_len  = 0;
  uint64_t buf_pos  = 0;
  cf_t     nco      = 1; // current phasor of the frequency shift
  cf_t     nco_step = 1;
};

// seconds: wall clock from the SDR, sample time in a capture
static double rx_clock(const rx_t& rx)
{
  return rx.from_buf ? (double)rx.buf_pos / rx.hw_srate : now_s();
}

// false once a capture is nearly used up (stop before srsRAN reads past its end
// and prints errors); always true when reading from the SDR
static bool capture_left(const rx_t& rx)
{
  return !rx.from_buf || rx.buf_pos + (uint64_t)(0.1 * rx.hw_srate) < rx.buf_len;
}

// start reading the capture from the beginning, shifted by -shift_hz
static void buf_rewind(rx_t& rx, double shift_hz)
{
  rx.buf_pos  = 0;
  rx.nco      = 1;
  double w    = -2 * M_PI * shift_hz / rx.hw_srate;
  __real__ rx.nco_step = cosf(w); // cf_t is GCC's C complex type here
  __imag__ rx.nco_step = sinf(w);
}

static int set_srate(rx_t& rx, double srate)
{
  if (rx.hw_srate > 0) {
    double   r     = rx.hw_srate / srate;
    uint32_t ratio = (uint32_t)(r + 0.5);
    if (ratio < 1 || fabs(r - ratio) > 1e-6) {
      fprintf(stderr, "hardware rate %.2f MHz is not an integer multiple of %.2f MHz\n", rx.hw_srate / 1e6,
              srate / 1e6);
      return -1;
    }
    if (rx.dec_init && rx.ratio == ratio) {
      for (uint32_t c = 0; c < rx.nof_rx; c++) {
        srsran_resampler_fft_reset_state(&rx.dec[c]);
      }
      return 0;
    }
    if (rx.dec_init) {
      for (uint32_t c = 0; c < rx.nof_rx; c++) {
        srsran_resampler_fft_free(&rx.dec[c]);
      }
      rx.dec_init = false;
    }
    if (ratio > 1) {
      for (uint32_t c = 0; c < rx.nof_rx; c++) {
        if (srsran_resampler_fft_init(&rx.dec[c], SRSRAN_RESAMPLER_MODE_DECIMATE, ratio)) {
          return -1;
        }
      }
      rx.dec_init = true;
    }
    rx.ratio = ratio;
  } else {
    srsran_rf_stop_rx_stream(&rx.rf);
    double got = srsran_rf_set_rx_srate(&rx.rf, srate);
    if (fabs(got - srate) > 1e3) {
      fprintf(stderr, "could not set sample rate %.2f MHz (got %.2f)\n", srate / 1e6, got / 1e6);
      return -1;
    }
    srsran_rf_start_rx_stream(&rx.rf, false);
  }
  return 0;
}

// reads from the radio that failed so far: a carrier during which it grew did not "have no cell", the radio failed
static int g_rx_fail = 0;

static int recv_cb(void* h, cf_t* data[SRSRAN_MAX_PORTS], uint32_t nsamples, srsran_timestamp_t* t)
{
  rx_t&    rx               = *(rx_t*)h;
  uint32_t n                = nsamples * rx.ratio;
  cf_t*    dst[MAX_RX]      = {};
  for (uint32_t c = 0; c < rx.nof_rx; c++) {
    dst[c] = data[c];
  }
  if (rx.ratio > 1) {
    if (n > rx.tmp_len) {
      for (uint32_t c = 0; c < rx.nof_rx; c++) {
        free(rx.tmp[c]);
        rx.tmp[c] = srsran_vec_cf_malloc(n);
      }
      rx.tmp_len = n;
    }
    for (uint32_t c = 0; c < rx.nof_rx; c++) {
      dst[c] = rx.tmp[c];
    }
  }
  int ret;
  if (rx.from_buf) {
    if (rx.buf_pos + n > rx.buf_len) {
      return -1; // end of the capture (callers stop earlier, see capture_left)
    }
    cf_t ph = rx.nco;
    for (uint32_t c = 0; c < rx.nof_rx; c++) {
      const cf_t* src = rx.buf[c] + rx.buf_pos;
      ph              = rx.nco; // the same shift for every antenna
      for (uint32_t i = 0; i < n; i++) {
        dst[c][i] = src[i] * ph;
        ph *= rx.nco_step;
      }
    }
    rx.nco = ph / sqrtf(__real__ ph * __real__ ph + __imag__ ph * __imag__ ph); // keep |phasor| = 1
    rx.buf_pos += n;
    if (t) {
      srsran_timestamp_init(t, 0, 0);
    }
    ret = n;
  } else {
    void* ptr[SRSRAN_MAX_CHANNELS] = {};
    for (uint32_t c = 0; c < rx.nof_rx; c++) {
      ptr[c] = dst[c];
    }
    ret = srsran_rf_recv_with_time_multi(&rx.rf, ptr, n, true, t ? &t->full_secs : nullptr,
                                         t ? &t->frac_secs : nullptr);
  }
  if (ret < 0 && !rx.from_buf) {
    g_rx_fail++; // the radio failed (see process_carrier: not the same as "no cell")
  }
  if (ret < 0 || rx.ratio == 1) {
    return ret;
  }
  for (uint32_t c = 0; c < rx.nof_rx; c++) {
    srsran_resampler_fft_run(&rx.dec[c], rx.tmp[c], data[c], n);
  }
  return nsamples;
}

/* ---- SI bookkeeping ---- */
struct si_state_t {
  bool             have_sib1 = false;
  std::set<int>    expected; // SIB numbers announced in SIB1 (plus SIB2)
  std::set<int>    received;
  uint32_t         win_ms = 0; // SI window length (SIB1 si-WindowLength)
  std::vector<int> period;     // SI periodicity in frames, per SI message, in SIB1's order
  std::vector<std::set<int> > si_sibs; // SIB numbers each SI message carries
  bool             rsrp_done   = false; // measured on the current cell
  bool             rsrp_logged = false; // written (after SIB1, or at the end)
  float            rsrp_dbm    = 0;
  bool             rsrp_valid  = false; // false: too weak above the noise (nothing is reported)
  float            rsrp_snr_db = 0;     // pilot SNR the noise subtraction was based on
  bool          done() const
  {
    return have_sib1 && std::includes(received.begin(), received.end(), expected.begin(), expected.end());
  }
};

static int sib_number(const std::string& s)
{
  // "sib2", "sib13-v920", "sibType3" -> 2, 13, 3
  size_t i = s.find_first_of("0123456789");
  return i == std::string::npos ? -1 : atoi(s.c_str() + i);
}

// the RSRP line, once per carrier (parse_save_sib keeps the first one)
static void log_rsrp(FILE* f, si_state_t& st)
{
  if (st.rsrp_done && !st.rsrp_logged) {
    if (st.rsrp_valid) {
      char buf[96];
      if (st.rsrp_snr_db > -90) {
        snprintf(buf, sizeof(buf), "\t[powermeasure]\t[{\"rsrp\":%.1f,\"snr\":%.1f}]", st.rsrp_dbm, st.rsrp_snr_db);
      } else {
        snprintf(buf, sizeof(buf), "\t[powermeasure]\t[{\"rsrp\":%.1f}]", st.rsrp_dbm);
      }
      log_line(f, "PHY", buf);
    }
    st.rsrp_logged = true;
  }
}

// how long to wait for the SI messages still missing: 3 periods of the slowest
// one (each is sent once per period, in its window), capped at cap_s. Without
// SIB1's schedule, cap_s.
static double si_wait(const si_state_t& st, double cap_s)
{
  int longest = 0; // frames
  for (size_t k = 0; k < st.si_sibs.size() && k < st.period.size(); k++) {
    for (int n : st.si_sibs[k]) {
      if (!st.received.count(n)) {
        longest = std::max(longest, st.period[k]);
        break;
      }
    }
  }
  if (longest == 0) {
    return st.si_sibs.empty() ? cap_s : 0.5; // nothing missing (RSRP may still be pending)
  }
  return std::min(cap_s, 3 * longest * 0.01 + 0.2);
}

// the carrier being decoded and how many unpack failures were already shown for it (see handle_dlsch)
static int g_earfcn      = -1;
static int g_unpack_fail = 0;
static int g_zero_crc    = 0; // all-zero transport blocks with a good CRC ignored on this carrier

// returns true if something new was decoded
static bool handle_dlsch(FILE* f, si_state_t& st, uint8_t* payload, uint32_t nbytes)
{
  asn1::rrc::bcch_dl_sch_msg_s msg;
  asn1::cbit_ref               bref(payload, nbytes);
  if (msg.unpack(bref) != asn1::SRSASN_SUCCESS) {
    // the CRC passed but the ASN.1 did not unpack: srsRAN only prints "Decoding failure". Show the payload
    // (the first 5 per carrier, 48 bytes each) to tell a message type it does not know from damage.
    if (g_unpack_fail++ < 5) {
      char hex[2 * 48 + 1];
      uint32_t n = std::min<uint32_t>(nbytes, 48);
      for (uint32_t i = 0; i < n; i++) {
        snprintf(hex + 2 * i, 3, "%02x", payload[i]);
      }
      printf("EARFCN %d: BCCH-DL-SCH payload did not unpack (%u bytes): %s%s\n", g_earfcn, nbytes, hex, nbytes > n ? "..." : "");
    }
    return false;
  }
  if (msg.msg.type().value != asn1::rrc::bcch_dl_sch_msg_type_c::types_opts::c1) {
    return false;
  }
  auto& c1 = msg.msg.c1();
  if (c1.type().value == asn1::rrc::bcch_dl_sch_msg_type_c::c1_c_::types_opts::sib_type1) {
    if (st.have_sib1) {
      return false;
    }
    st.have_sib1 = true;
    st.expected.insert(2);
    st.win_ms = c1.sib_type1().si_win_len.to_number();
    for (auto& si : c1.sib_type1().sched_info_list) {
      st.period.push_back(si.si_periodicity.to_number());
      st.si_sibs.emplace_back();
      if (st.si_sibs.size() == 1) {
        st.si_sibs.back().insert(2); // SIB2 is always in the first SI message
      }
      for (auto& t : si.sib_map_info) {
        st.expected.insert(sib_number(t.to_string()));
        st.si_sibs.back().insert(sib_number(t.to_string()));
      }
    }
    log_content(f, msg);
    return true;
  }
  if (c1.type().value == asn1::rrc::bcch_dl_sch_msg_type_c::c1_c_::types_opts::sys_info) {
    auto& si = c1.sys_info();
    if (si.crit_exts.type().value != asn1::rrc::sys_info_s::crit_exts_c_::types_opts::sys_info_r8) {
      return false;
    }
    bool is_new = false;
    for (auto& item : si.crit_exts.sys_info_r8().sib_type_and_info) {
      int n = sib_number(item.type().to_string());
      if (n > 0 && !st.received.count(n)) {
        st.received.insert(n);
        is_new = true;
      }
    }
    if (is_new) {
      log_content(f, msg);
    }
    return is_new;
  }
  return false;
}

/* ---- PDSCH with SI-RNTI ----
 * Like srsran_ue_dl_find_and_decode, plus what srsue's MAC does for BCCH:
 * - redundancy version: from the DCI when it has one (1A); otherwise (1C) from
 *   36.321 5.3.1: SIB1 k = (SFN/2) mod 4, SI messages k = subframe index in the
 *   SI window mod 4, rv = ceil(3/2 k) mod 4 (ue_dl applies SIB1's formula to all)
 * - soft combining: retransmissions of one SIB1 (80 ms period) or of one SI
 *   message (one window) add up in the same soft buffer, which is what decodes
 *   low-SNR cells
 * If that fails and the DCI had no RV, the four RVs are tried on their own
 * (another buffer), in case the window position is not what SIB1 implies.
 * Returns -1 on error, 0 without an SI-RNTI DCI, 1 with a DCI (*crc = decoded). */
struct combine_t {
  srsran_softbuffer_rx_t comb, single;
  int64_t                key = -1; // SIB1 period or SI window being combined
  int                    tbs = -1;
};

static int decode_si(srsran_ue_dl_t*     q,
                     srsran_dl_sf_cfg_t* sf,
                     srsran_ue_dl_cfg_t* cfg,
                     srsran_pdsch_cfg_t* pdsch,
                     uint8_t*            payload,
                     bool                search,
                     int                 rv_hint, // -1: unknown
                     int64_t             key,
                     combine_t&          cb,
                     bool*               crc)
{
  *crc = false;
  srsran_ue_dl_set_mi_auto(q);
  if (srsran_ue_dl_decode_fft_estimate(q, sf, cfg) < 0) {
    return -1;
  }
  if (!search) {
    return 0; // channel estimate only (RSRP and CFO tracking)
  }
  srsran_dci_dl_t dci[SRSRAN_MAX_DCI_MSG] = {};
  if (srsran_ue_dl_find_dl_dci(q, sf, cfg, SRSRAN_SIRNTI, dci) != 1) {
    // Blind CFI: under co-channel interference (e.g. two sectors of one eNB on
    // the carrier) the PCFICH often decodes a wrong CFI, and the PDCCH is then
    // read from the wrong symbols. Try the other values (the PDSCH's 24-bit CRC
    // still guards the result).
    uint32_t decoded = sf->cfi;
    uint32_t lo = q->cell.nof_prb <= 10 ? 2 : 1, hi = lo + 2;
    bool     found = false;
    for (uint32_t c = lo; c <= hi && !found; c++) {
      if (c == decoded) {
        continue;
      }
      sf->cfi = c;
      found   = srsran_pdcch_extract_llr(&q->pdcch, sf, &q->chest_res, q->sf_symbols) == SRSRAN_SUCCESS &&
              srsran_ue_dl_find_dl_dci(q, sf, cfg, SRSRAN_SIRNTI, dci) == 1;
    }
    if (!found) {
      sf->cfi = decoded;
      return 0;
    }
  }
  if (srsran_ue_dl_dci_to_pdsch_grant(q, sf, cfg, &dci[0], &pdsch->grant) || !pdsch->grant.tb[0].enabled) {
    return 0;
  }
  bool dci_rv = pdsch->grant.tb[0].rv >= 0;
  int  rv     = dci_rv ? pdsch->grant.tb[0].rv : rv_hint;
  int  tbs    = pdsch->grant.tb[0].tbs;
  auto decode = [&](srsran_softbuffer_rx_t* sb, int r, bool reset) -> int {
    pdsch->softbuffers.rx[0] = sb;
    pdsch->grant.tb[0].rv    = r;
    if (reset) {
      srsran_softbuffer_rx_reset_tbs(sb, (uint32_t)tbs);
    }
    srsran_pdsch_res_t res[SRSRAN_MAX_CODEWORDS] = {};
    res[0].payload                               = payload;
    if (srsran_ue_dl_decode_pdsch(q, sf, pdsch, res)) {
      return -1;
    }
    *crc = res[0].crc;
    // An all-zero block has an all-zero CRC, so noise that decodes to zeros "passes" the CRC. It is not a
    // message: treat it as a failure (the soft buffer and the other redundancy versions go on). Left in, it
    // unpacked as a SIB2 with every field at its minimum (README 71).
    if (*crc && tbs > 0 && std::all_of(payload, payload + tbs / 8, [](uint8_t b) { return b == 0; })) {
      *crc = false;
      if (g_zero_crc++ < 2) {
        printf("EARFCN %d: all-zero payload with a good CRC ignored (%d bytes)\n", g_earfcn, tbs / 8);
      }
    }
    return 0;
  };
  if (rv >= 0) {
    bool fresh = key != cb.key || tbs != cb.tbs;
    cb.key     = key;
    cb.tbs     = tbs;
    if (decode(&cb.comb, rv, fresh) < 0) {
      return -1;
    }
    if (*crc) {
      cb.key = -1; // decoded: start over with the next transmission
    }
  }
  if (!*crc && !dci_rv) {
    const int rvs[4] = {0, 2, 3, 1};
    for (int k = 0; k < 4 && !*crc; k++) {
      if (rvs[k] != rv && decode(&cb.single, rvs[k], true) < 0) {
        return -1;
      }
    }
  }
  return 1;
}

// SI message window containing this subframe (36.331 5.2.3): for the n-th SI
// message of SIB1, x = n * w; the window starts in subframe x mod 10 of the frame
// with SFN mod T = floor(x / 10) and lasts w subframes. Returns false outside
// every window; else its index n, the subframe index i in it and its start tti.
static bool si_window(const si_state_t& st, uint32_t tti, int* n, uint32_t* i, uint32_t* start)
{
  for (size_t k = 0; k < st.period.size() && st.win_ms > 0; k++) {
    uint32_t x   = k * st.win_ms;
    uint32_t per = st.period[k] * 10;
    uint32_t rel = (tti + 10240 - x % per) % per;
    if (rel < st.win_ms) {
      *n     = (int)k;
      *i     = rel;
      *start = (tti + 10240 - rel) % 10240;
      return true;
    }
  }
  return false;
}

/* ---- one carrier: search, MIB, SIB1, SI messages ---- */
// a cell the PSS/SSS search saw: what the MIB decoder needs to lock on it
struct cand_t {
  uint32_t            id;
  srsran_cp_t         cp;
  srsran_frame_type_t frame_type;
  float               cfo, psr, mode;
};

// forced: do not search, decode this cell (an extra cell of the carrier); others: receives the cells
// the search saw after the one it decoded (PSR order), for the extra cells
static const char* process_carrier(rx_t&         rx,
                                   const args_t& args,
                                   int           earfcn,
                                   float         gain,
                                   double        offset,
                                   FILE*         f,
                                   si_state_t&   st, // kept across acquisitions of one carrier
                                   int&          pci_lock, // PCI of the first acquisition (-1: none yet)
                                   double        capture_center = 0,
                                   const cand_t* forced = nullptr,
                                   std::vector<cand_t>* others = nullptr)
{
  if (earfcn != g_earfcn) {
    g_earfcn      = earfcn;
    g_unpack_fail = 0;
    g_zero_crc    = 0;
  }
  double dl = srsran_band_fd(earfcn) * 1e6;
  if (dl <= 0) {
    return "error";
  }
  if (rx.from_buf) {
    buf_rewind(rx, dl + offset - capture_center);
    printf("EARFCN %d: %.1f MHz from the capture (%+.2f MHz)\n", earfcn, dl / 1e6, (dl + offset - capture_center) / 1e6);
  } else {
    srsran_rf_set_rx_gain(&rx.rf, gain);
    srsran_rf_set_rx_freq(&rx.rf, 0, dl + offset);
    printf("EARFCN %d: %.1f MHz (offset %.0f Hz), gain %.0f\n", earfcn, dl / 1e6, offset, gain);
  }
  double    t0       = rx_clock(rx);
  const int rx_fail0 = g_rx_fail;

  /* 1. PSS/SSS search and MIB at 1.92 MSPS */
  double        t_search = t0 + args.search_s;
  float         cfo      = 0;
  srsran_cell_t cell     = {};
  uint8_t       bch[SRSRAN_BCH_PAYLOAD_LEN] = {};
  {
    // PSS/SSS candidates in PSR order; a candidate only counts once its PBCH
    // decodes (a weak or false PSS/SSS detection fails there), else search again
    srsran_ue_cellsearch_t cs;
    srsran_ue_mib_sync_t   ue_mib;
    if (srsran_ue_cellsearch_init_multi(&cs, SRSRAN_DEFAULT_MAX_FRAMES_PSS, recv_cb, rx.nof_rx, &rx)) {
      return "error";
    }
    if (srsran_ue_mib_sync_init_multi(&ue_mib, recv_cb, rx.nof_rx, &rx)) {
      srsran_ue_cellsearch_free(&cs);
      return "error";
    }
    srsran_ue_cellsearch_set_nof_valid_frames(&cs, SRSRAN_DEFAULT_NOF_VALID_PSS_FRAMES);
    bool found = false;
    // lock on one candidate: the MIB must decode (a false PSS/SSS detection fails there)
    auto try_cell = [&](const cand_t& r) {
      cell            = {};
      cell.id         = r.id;
      cell.cp         = r.cp;
      cell.frame_type = r.frame_type;
      srsran_ue_mib_sync_set_cell(&ue_mib, cell);
      srsran_ue_sync_reset(&ue_mib.ue_sync);
      ue_mib.ue_sync.cfo_current_value       = r.cfo / 15000;
      ue_mib.ue_sync.cfo_is_copied           = true;
      ue_mib.ue_sync.cfo_correct_enable_find = true;
      srsran_sync_set_cfo_cp_enable(&ue_mib.ue_sync.sfind, false, 0);
      int n = srsran_ue_mib_sync_decode(&ue_mib, 40, bch, &cell.nof_ports, nullptr);
      if (args.verbose) {
        printf("  candidate PCI %d PSR %.2f mode %.2f CFO %.0f Hz: MIB %s (%.1f s)\n", r.id, r.psr, r.mode, r.cfo,
               n == 1 ? "yes" : "no", rx_clock(rx) - t0);
      }
      if (n == 1) {
        cfo = srsran_ue_sync_get_cfo(&ue_mib.ue_sync);
        return true;
      }
      return false;
    };
    if (forced) { // an extra cell seen by the first search: no new search
      found = !set_srate(rx, SRSRAN_CS_SAMP_FREQ) && try_cell(*forced);
    }
    while (!forced && !found && !go_exit && rx_clock(rx) < t_search && capture_left(rx)) {
      srsran_ue_cellsearch_result_t res[3] = {};
      uint32_t                      best   = 0;
      if (set_srate(rx, SRSRAN_CS_SAMP_FREQ) || srsran_ue_cellsearch_scan(&cs, res, &best) < 0) {
        break;
      }
      int order[3] = {0, 1, 2};
      std::sort(order, order + 3, [&](int a, int b) { return res[a].psr > res[b].psr; });
      for (int k = 0; k < 3 && !found && !go_exit && rx_clock(rx) < t_search && capture_left(rx); k++) {
        const srsran_ue_cellsearch_result_t& r = res[order[k]];
        if (r.psr <= 0 || r.mode <= 0) {
          continue;
        }
        if (try_cell({r.cell_id, r.cp, r.frame_type, r.cfo, r.psr, r.mode})) {
          found = true;
          // the other PSS groups the search saw (weaker): the next sectors of the carrier
          for (int k2 = k + 1; others && k2 < 3; k2++) {
            const srsran_ue_cellsearch_result_t& o = res[order[k2]];
            if (o.psr > 0 && o.mode > 0) {
              others->push_back({o.cell_id, o.cp, o.frame_type, o.cfo, o.psr, o.mode});
            }
          }
        }
      }
    }
    srsran_ue_mib_sync_free(&ue_mib);
    srsran_ue_cellsearch_free(&cs);
    if (!found) {
      if (g_rx_fail != rx_fail0) {
        printf("EARFCN %d: %d radio read(s) failed during the search: reported as error, not as no cell\n", earfcn,
               g_rx_fail - rx_fail0);
        return "error";
      }
      return "nocell";
    }
  }

  /* 2. MIB */
  {
    srsran_pbch_mib_unpack(bch, &cell, nullptr);
    // another cell of the carrier (e.g. the next sector of the eNB): once SIB1
    // of the first one is in, a new acquisition must not add its SIBs to that
    // reading; before that, go on with the new cell (and measure its RSRP)
    if (pci_lock >= 0 && (int)cell.id != pci_lock) {
      if (st.have_sib1) {
        printf("EARFCN %d: acquired PCI %d instead of %d, not used\n", earfcn, cell.id, pci_lock);
        return "other";
      }
      st.rsrp_done = false;
    }
    pci_lock = (int)cell.id;
    char line[160];
    snprintf(line, sizeof(line), "Found Cell:  Mode=%s, PCI=%d, PRB=%d, Ports=%d, CP=%s, CFO=%.1f KHz",
             cell.frame_type == SRSRAN_FDD ? "FDD" : "TDD", cell.id, cell.nof_prb, cell.nof_ports,
             cell.cp == SRSRAN_CP_NORM ? "Normal" : "Extended", cfo / 1e3);
    printf("%s (%.1f s)\n", line, rx_clock(rx) - t0);
    log_line(f, "PHY", line);
    uint8_t                   packed[4] = {};
    asn1::rrc::bcch_bch_msg_s mib;
    srsran_bit_pack_vector(bch, packed, SRSRAN_BCH_PAYLOAD_LEN);
    asn1::cbit_ref bref(packed, 3);
    if (mib.unpack(bref) == asn1::SRSASN_SUCCESS) {
      log_content(f, mib);
    }
  }

  /* 3. SIB1 and SI messages at the cell's sample rate */
  int srate = srsran_sampling_freq_hz(cell.nof_prb);
  if (srate < 0 || set_srate(rx, srate)) {
    fprintf(stderr, "EARFCN %d: %d PRB not supported at this hardware rate\n", earfcn, cell.nof_prb);
    return "mib";
  }
  uint32_t max_samples                 = 3 * SRSRAN_SF_LEN_PRB(cell.nof_prb);
  cf_t*    sf_buf[SRSRAN_MAX_PORTS]    = {}; // one per receive antenna
  uint8_t* data[SRSRAN_MAX_CODEWORDS] = {};
  for (uint32_t c = 0; c < rx.nof_rx; c++) {
    sf_buf[c] = srsran_vec_cf_malloc(max_samples);
  }
  data[0]                              = srsran_vec_u8_malloc(2000 * 8);

  srsran_ue_sync_t       ue_sync;
  srsran_ue_mib_t        ue_mib;
  srsran_ue_dl_t         ue_dl;
  srsran_ue_dl_cfg_t     dl_cfg    = {};
  srsran_dl_sf_cfg_t     sf_cfg    = {};
  srsran_pdsch_cfg_t     pdsch_cfg = {};
  combine_t              cb;
  const char*            status = "mib";
  const int              rx_fail_sib0 = g_rx_fail; // radio read failures from here on belong to the SIB phase
  if (srsran_ue_sync_init_multi_decim(&ue_sync, cell.nof_prb, false, recv_cb, rx.nof_rx, &rx, 0) ||
      srsran_ue_sync_set_cell(&ue_sync, cell) || srsran_ue_mib_init(&ue_mib, sf_buf[0], cell.nof_prb) ||
      srsran_ue_mib_set_cell(&ue_mib, cell) || srsran_ue_dl_init(&ue_dl, sf_buf, cell.nof_prb, rx.nof_rx) ||
      srsran_ue_dl_set_cell(&ue_dl, cell) || srsran_softbuffer_rx_init(&cb.comb, cell.nof_prb) ||
      srsran_softbuffer_rx_init(&cb.single, cell.nof_prb)) {
    fprintf(stderr, "Error initialising the PHY\n");
    return "error";
  }
  {
    static std::set<uint32_t> saved_prb; // new bandwidth: its plans were just computed
    if (saved_prb.insert(cell.nof_prb).second) {
      wisdom_save();
    }
  }
  ue_sync.cfo_current_value        = cfo / 15000;
  ue_sync.cfo_is_copied            = true;
  ue_sync.cfo_correct_enable_find  = true;
  ue_sync.cfo_correct_enable_track = true;
  srsran_sync_set_cfo_cp_enable(&ue_sync.sfind, false, 0);

  // receiver settings as srsue's defaults (phy_common::set_ue_dl_cfg / set_pdsch_cfg)
  dl_cfg.chest_cfg.filter_type          = SRSRAN_CHEST_FILTER_GAUSS;
  dl_cfg.chest_cfg.filter_coef[0]       = 4;
  dl_cfg.chest_cfg.filter_coef[1]       = 1.0f;
  dl_cfg.chest_cfg.noise_alg            = SRSRAN_NOISE_ALG_REFS;
  dl_cfg.chest_cfg.estimator_alg        = SRSRAN_ESTIMATOR_ALG_AVERAGE;
  dl_cfg.chest_cfg.cfo_estimate_enable  = true;
  dl_cfg.chest_cfg.cfo_estimate_sf_mask = 1023;
  dl_cfg.cfg.tm                         = cell.nof_ports > 1 ? SRSRAN_TM2 : SRSRAN_TM1;
  pdsch_cfg.rnti                        = SRSRAN_SIRNTI;
  pdsch_cfg.max_nof_iterations          = 8;
  pdsch_cfg.decoder_type                = SRSRAN_MIMO_DECODER_MMSE;
  pdsch_cfg.csi_enable                  = true;

  bool       have_sfn  = false;
  uint32_t   sfn       = 0;
  double     rsrp_sum  = 0; // linear power sums over the 20 measurements (noise subtracted at the end)
  double     noise_sum = 0;
  int        rsrp_n    = 0;
  double     deadline  = rx_clock(rx) + (st.have_sib1 ? si_wait(st, args.si_s) : args.sib1_s);
  uint32_t   n_sf = 0, n_nosync = 0, n_nosfn = 0, n_dci = 0, n_crc = 0;
  uint32_t   prev_sf   = 0;
  uint32_t   frames_since_pbch = 0;
  double     last_sync = rx_clock(rx);
  double     last_sfn  = rx_clock(rx);
  uint32_t   n_reset   = 0;
  while (!go_exit && rx_clock(rx) < deadline && capture_left(rx) && !(st.done() && st.rsrp_logged)) {
    cf_t* bufs[SRSRAN_MAX_CHANNELS] = {sf_buf[0], sf_buf[1]};
    int   n                         = srsran_ue_sync_zerocopy(&ue_sync, bufs, max_samples);
    if (n < 0) {
      fprintf(stderr, "ue_sync error\n");
      break;
    }
    if (n != 1) {
      have_sfn = false; // lost sync: read the SFN again from the PBCH
      n_nosync++;
      if (rx_clock(rx) - last_sync > 1.0) {
        break; // lost the cell
      }
      continue;
    }
    last_sync = rx_clock(rx);
    n_sf++;
    uint32_t sf_idx = srsran_ue_sync_get_sfidx(&ue_sync);
    if (have_sfn && sf_idx != (prev_sf + 1) % 10) {
      have_sfn = false; // subframes lost (samples dropped): the SFN count is off
    }
    prev_sf = sf_idx;
    // read the SFN from the PBCH when unknown, and check it every 32 frames
    if (sf_idx == 0 && (!have_sfn || ++frames_since_pbch >= 32)) {
      uint8_t bch[SRSRAN_BCH_PAYLOAD_LEN];
      int     sfn_offset = 0;
      if (srsran_ue_mib_decode(&ue_mib, bch, nullptr, &sfn_offset) == SRSRAN_UE_MIB_FOUND) {
        srsran_cell_t c       = cell;
        uint32_t      new_sfn = 0;
        srsran_pbch_mib_unpack(bch, &c, &new_sfn);
        sfn               = (new_sfn + sfn_offset) % 1024;
        have_sfn          = true;
        frames_since_pbch = 0;
      }
    }
    if (!have_sfn) {
      n_nosfn++;
      // synced but no PBCH at "subframe 0": subframe 0/5 taken from a wrong SSS
      // decision stays wrong while tracking; search the timing again
      if (rx_clock(rx) - last_sfn > 0.2) {
        srsran_ue_sync_reset(&ue_sync);
        last_sfn = rx_clock(rx);
        n_reset++;
      }
      continue;
    }
    last_sfn = rx_clock(rx);
    // SIB1: subframe 5 of even frames; SI messages: in the other subframes
    bool     sib1_sf = sf_idx == 5 && sfn % 2 == 0;
    bool     search  = st.have_sib1 ? !sib1_sf : sib1_sf;
    uint32_t tti     = sfn * 10 + sf_idx;
    sf_cfg.tti       = tti;
    // redundancy version and combining key (see decode_si)
    int     rv_hint = -1;
    int64_t key     = -1;
    if (sib1_sf) {
      rv_hint = ((uint32_t)ceilf(1.5f * ((sfn / 2) % 4))) % 4;
      key     = 100000 + sfn / 8; // one SIB1 per 80 ms
    } else {
      int      n;
      uint32_t i, start;
      if (si_window(st, tti, &n, &i, &start)) {
        rv_hint = ((uint32_t)ceilf(1.5f * (i % 4))) % 4;
        key     = 200000 + n * 10240 + start;
      }
    }
    bool crc = false;
    int  nb  = decode_si(&ue_dl, &sf_cfg, &dl_cfg, &pdsch_cfg, data[0], search, rv_hint, key, cb, &crc);
    if (nb < 0) {
      fprintf(stderr, "PDSCH decoding error\n");
      break;
    }
    // CFO measured on the reference signals feeds ue_sync's tracking loop, as in srsue
    if (std::isnormal(ue_dl.chest_res.cfo)) {
      srsran_ue_sync_set_cfo_ref(&ue_sync, ue_dl.chest_res.cfo);
    }
    if (search) {
      if (!st.rsrp_done && isnormal(ue_dl.chest_res.rsrp) && isnormal(ue_dl.chest_res.rsrp_dbm)) {
        rsrp_sum += ue_dl.chest_res.rsrp;
        noise_sum += std::isnormal(ue_dl.chest_res.noise_estimate) ? ue_dl.chest_res.noise_estimate : 0.0;
        if (++rsrp_n == 20) {
          // the pilot power includes the noise (|h + n|^2): take it out, the way the channel estimator measures it:
          // its noise estimate is 0.8 x the noise power per RE for a flat channel (checked on synthetic pilots), so
          // k = 1.25; a weak cell would otherwise read up to the noise floor. Below SNR -3 dB: no value.
          const double p_sig   = rsrp_sum / rsrp_n;
          const double p_noise = args.noise_k * noise_sum / rsrp_n;
          const double p_corr  = p_sig - p_noise;
          st.rsrp_valid        = args.noise_k <= 0 || (p_corr > 0 && p_corr >= 0.5 * p_noise);
          st.rsrp_snr_db       = p_noise > 0 && p_corr > 0 ? (float)(10 * log10(p_corr / p_noise)) : -99.0f;
          st.rsrp_dbm = (float)(10 * log10(args.noise_k > 0 && p_corr > 0 ? p_corr : p_sig) + 30) - (gain + args.gain_offset);
          st.rsrp_done = true;
        }
      }
      if (st.have_sib1) {
        log_rsrp(f, st); // the cell is settled: its RSRP can go out
      }
      n_dci += nb > 0;
      n_crc += crc;
      if (args.verbose && (!st.have_sib1 || nb > 0)) {
        printf("  sfn %4d sf %d: dci %d crc %s tbs %d snr %.1f dB cfi %d cfo %.0f Hz ref_cfo %.0f Hz\n", sfn, sf_idx,
               nb, crc ? "ok" : "--", pdsch_cfg.grant.tb[0].tbs, ue_dl.chest_res.snr_db, sf_cfg.cfi,
               srsran_ue_sync_get_cfo(&ue_sync), ue_dl.chest_res.cfo * 15000);
      }
      if (crc && handle_dlsch(f, st, data[0], pdsch_cfg.grant.tb[0].tbs / 8)) {
        deadline = rx_clock(rx) + si_wait(st, args.si_s); // something new: keep listening
      }
    }
    if (sf_idx == 9) {
      sfn = (sfn + 1) % 1024;
    }
  }
  status = st.done() ? "sibs" : st.have_sib1 ? "sib1" : "mib";
  printf("EARFCN %d: %s, %zu of %zu SI SIBs (%.1f s)\n", earfcn, status, st.received.size(), st.expected.size(),
         rx_clock(rx) - t0);
  if (strcmp(status, "sibs") != 0 && g_rx_fail != rx_fail_sib0) {
    // the cell was found, so this stays mib/sib1 (what was decoded is kept), but it may be partly the radio's fault
    printf("EARFCN %d: %d radio read(s) failed while decoding the SIBs: the result is probably incomplete\n", earfcn,
           g_rx_fail - rx_fail_sib0);
  }
  if (args.verbose) {
    printf("  subframes %u, not synced %u, no SFN %u (resets %u), SI-RNTI DCIs %u, CRC ok %u\n", n_sf, n_nosync,
           n_nosfn, n_reset, n_dci, n_crc);
  }

  srsran_ue_dl_free(&ue_dl);
  srsran_ue_mib_free(&ue_mib);
  srsran_ue_sync_free(&ue_sync);
  srsran_softbuffer_rx_free(&cb.comb);
  srsran_softbuffer_rx_free(&cb.single);
  for (uint32_t c = 0; c < rx.nof_rx; c++) {
    free(sf_buf[c]);
  }
  free(data[0]);
  return status;
}

// Build (and free) the PHY objects of every bandwidth, as run_carrier does, so that
// their FFT plans are computed now, without an SDR, and saved
static void warm_plans(uint32_t nof_rx)
{
  static const uint32_t prbs[] = {6, 15, 25, 50, 100}; // 1.4, 3, 5, 10, 20 MHz
  srsran_use_standard_symbol_size(true); // as main(): FFT sizes 128 ... 2048, the ones run_carrier plans
  std::set<uint32_t>    ratios;
  rx_t                  rx; // handle for the receive callbacks, which are never called here
  rx.nof_rx             = nof_rx;
  double                t_all = now_s();
  for (uint32_t prb : prbs) {
    double        t0   = now_s();
    int           srate = srsran_sampling_freq_hz(prb);
    uint32_t      ratio = srate > 0 ? (uint32_t)(30.72e6 / srate + 0.5) : 1;
    srsran_cell_t cell  = {};
    cell.id             = 1;
    cell.nof_prb        = prb;
    cell.nof_ports      = 2;
    cell.cp             = SRSRAN_CP_NORM;
    cell.frame_type     = SRSRAN_FDD;
    cell.phich_length   = SRSRAN_PHICH_NORM;
    cell.phich_resources = SRSRAN_PHICH_R_1;
    // software decimation from the bladeRF's fixed 30.72 MSPS
    if (ratio > 1 && ratios.insert(ratio).second) {
      srsran_resampler_fft_t dec[MAX_RX] = {};
      for (uint32_t c = 0; c < nof_rx; c++) {
        if (srsran_resampler_fft_init(&dec[c], SRSRAN_RESAMPLER_MODE_DECIMATE, ratio) == 0) {
          srsran_resampler_fft_free(&dec[c]);
        }
      }
    }
    cf_t* sf_buf[SRSRAN_MAX_PORTS] = {};
    for (uint32_t c = 0; c < nof_rx; c++) {
      sf_buf[c] = srsran_vec_cf_malloc(3 * SRSRAN_SF_LEN_PRB(prb));
    }
    srsran_ue_sync_t ue_sync;
    srsran_ue_mib_t  ue_mib;
    srsran_ue_dl_t   ue_dl;
    if (srsran_ue_sync_init_multi_decim(&ue_sync, prb, false, recv_cb, nof_rx, &rx, 0) == 0) {
      srsran_ue_sync_set_cell(&ue_sync, cell);
      srsran_ue_sync_free(&ue_sync);
    }
    if (srsran_ue_mib_init(&ue_mib, sf_buf[0], prb) == 0) {
      srsran_ue_mib_set_cell(&ue_mib, cell);
      srsran_ue_mib_free(&ue_mib);
    }
    if (srsran_ue_dl_init(&ue_dl, sf_buf, prb, nof_rx) == 0) {
      srsran_ue_dl_set_cell(&ue_dl, cell);
      srsran_ue_dl_free(&ue_dl);
    }
    if (prb == 6) { // cell search at 1.92 MSPS
      srsran_ue_cellsearch_t cs;
      srsran_ue_mib_sync_t   mib_sync;
      if (srsran_ue_cellsearch_init_multi(&cs, SRSRAN_DEFAULT_MAX_FRAMES_PSS, recv_cb, nof_rx, &rx) == 0) {
        srsran_ue_cellsearch_free(&cs);
      }
      if (srsran_ue_mib_sync_init_multi(&mib_sync, recv_cb, nof_rx, &rx) == 0) {
        srsran_ue_mib_sync_free(&mib_sync);
      }
    }
    for (uint32_t c = 0; c < nof_rx; c++) {
      free(sf_buf[c]);
    }
    wisdom_save();
    printf("FFT plans for %u PRB: %.1f s\n", prb, now_s() - t0);
    fflush(stdout);
  }
  printf("FFT plans saved in %s (%.1f s)\n", wisdom_path().c_str(), now_s() - t_all);
}

static const char* run_carrier(rx_t&         rx,
                               const args_t& args,
                               int           earfcn,
                               float         gain,
                               double        offset,
                               const char*   path,
                               double        capture_center = 0)
{
  FILE* f = stdout;
  if (path && *path) {
    f = fopen(path, "w");
    if (!f) {
      perror(path);
      return "error";
    }
  }
  // A cell with a MIB but no SIB1 usually means a bad timing lock (low SNR from
  // the first subframe, e.g. another cell with the same PSS): acquire again
  // (also when the SI messages stall after SIB1); what was decoded is kept
  si_state_t  st;
  int         pci    = -1;
  double      t0     = rx_clock(rx);
  std::vector<cand_t> others; // other cells of the carrier the first search saw
  const char* status = process_carrier(rx, args, earfcn, gain, offset, f, st, pci, capture_center, nullptr, &others);
  for (int k = 1; k < 4 && (strcmp(status, "mib") == 0 || strcmp(status, "sib1") == 0) && !go_exit &&
                  !rx.from_buf && rx_clock(rx) - t0 < args.carrier_s;
       k++) {
    const char* again = process_carrier(rx, args, earfcn, gain, offset, f, st, pci, capture_center);
    if (strcmp(again, "nocell") != 0 && strcmp(again, "error") != 0 && strcmp(again, "other") != 0) {
      status = again;
    }
  }
  log_rsrp(f, st); // no SIB1: the RSRP of the last cell acquired
  log_line(f, "DEC", std::string("[decoder] done ") + status);
  if (f != stdout) {
    fclose(f);
  }
  // the other cells (sectors) of the carrier: each one with its own log file
  // (<log>.cell2, .cell3), announced as "extra <earfcn> <file>" before the "done" line
  if (pci >= 0 && args.max_cells > 1 && !go_exit) {
    int n_cell = 1;
    for (const cand_t& c : others) {
      if (n_cell >= args.max_cells || go_exit || (int)c.id == pci || !capture_left(rx)) {
        continue;
      }
      std::string log2 = path && *path ? std::string(path) + ".cell" + std::to_string(n_cell + 1) : "";
      FILE*       f2   = stdout;
      if (!log2.empty() && !(f2 = fopen(log2.c_str(), "w"))) {
        perror(log2.c_str());
        continue;
      }
      si_state_t  st2;
      int         pci2  = -1;
      double      t1    = rx_clock(rx);
      const char* s2    = process_carrier(rx, args, earfcn, gain, offset, f2, st2, pci2, capture_center, &c);
      // a cell left at the MIB or SIB1 (bad timing lock): once more, as for the first cell
      for (int k = 1; k < 2 && (strcmp(s2, "mib") == 0 || strcmp(s2, "sib1") == 0) && !go_exit && !rx.from_buf &&
                      rx_clock(rx) - t1 < args.carrier_s;
           k++) {
        const char* again = process_carrier(rx, args, earfcn, gain, offset, f2, st2, pci2, capture_center, &c);
        if (strcmp(again, "nocell") != 0 && strcmp(again, "error") != 0 && strcmp(again, "other") != 0) {
          s2 = again;
        }
      }
      if (pci2 < 0) { // MIB not decoded: that PSS group was a false detection or too weak
        printf("EARFCN %d: PCI %u (PSR %.1f) seen by the search, no MIB: not a cell here\n", earfcn, c.id, c.psr);
        if (f2 != stdout) {
          fclose(f2);
          remove(log2.c_str());
        }
        continue;
      }
      printf("EARFCN %d: extra cell PCI %d (PSR %.1f): %s\n", earfcn, pci2, c.psr, s2);
      log_rsrp(f2, st2);
      log_line(f2, "DEC", std::string("[decoder] done ") + s2);
      if (f2 != stdout) {
        fclose(f2);
        printf("extra %d %s\n", earfcn, log2.c_str());
      }
      n_cell++;
    }
  }
  return status;
}

/* ---- wide mode: one capture, several carriers ---- */
static uint64_t buf_cap = 0;

static bool capture(rx_t& rx, double center, float gain, double seconds)
{
  if (rx.hw_srate <= 0) {
    fprintf(stderr, "wide mode needs a fixed hardware rate (-r)\n");
    return false;
  }
  uint64_t n = (uint64_t)(seconds * rx.hw_srate);
  if (n > buf_cap) {
    bool ok = true;
    for (uint32_t c = 0; c < rx.nof_rx; c++) {
      free(rx.buf[c]);
      rx.buf[c] = srsran_vec_cf_malloc(n);
      ok &= rx.buf[c] != nullptr;
    }
    buf_cap = ok ? n : 0;
    if (!ok) {
      fprintf(stderr, "no memory for a %.1f s capture\n", seconds);
      return false;
    }
  }
  srsran_rf_set_rx_gain(&rx.rf, gain);
  srsran_rf_set_rx_freq(&rx.rf, 0, center);
  const uint32_t chunk = 1 << 16;
  double         t0    = now_s();
  // drop what the SDR buffered before and while retuning: libbladeRF alone
  // holds up to ~50 ms (32 buffers + 16 transfers of 32768 samples at 30.72 MSPS)
  for (uint64_t d = 0; d < (uint64_t)(0.2 * rx.hw_srate); d += chunk) {
    void* ptr[SRSRAN_MAX_CHANNELS] = {rx.buf[0], rx.buf[1]};
    srsran_rf_recv_with_time_multi(&rx.rf, ptr, chunk, true, nullptr, nullptr);
  }
  for (uint64_t pos = 0; pos < n; pos += chunk) {
    uint32_t len                   = (uint32_t)std::min<uint64_t>(chunk, n - pos);
    void*    ptr[SRSRAN_MAX_CHANNELS] = {rx.buf[0] + pos, rx.buf[1] ? rx.buf[1] + pos : nullptr};
    if (srsran_rf_recv_with_time_multi(&rx.rf, ptr, len, true, nullptr, nullptr) < 0) {
      return false;
    }
  }
  rx.buf_len = n;
  printf("captured %.1f s at %.1f MHz, %.2f MSPS (%.1f s)\n", seconds, center / 1e6, rx.hw_srate / 1e6, now_s() - t0);
  return true;
}

// quick look for a cell on one EARFCN of the capture: PSS/SSS, then PBCH.
// Returns the PCI, or -1.
static int probe_earfcn(rx_t& rx, int earfcn, double center, double offset, float* psr)
{
  double dl = srsran_band_fd(earfcn) * 1e6;
  buf_rewind(rx, dl + offset - center);
  if (set_srate(rx, SRSRAN_CS_SAMP_FREQ)) {
    return -1;
  }
  srsran_ue_cellsearch_t cs;
  if (srsran_ue_cellsearch_init_multi(&cs, 8, recv_cb, rx.nof_rx, &rx)) {
    return -1;
  }
  srsran_ue_cellsearch_set_nof_valid_frames(&cs, 4);
  srsran_ue_cellsearch_result_t res[3] = {};
  uint32_t                      best   = 0;
  int                           n      = srsran_ue_cellsearch_scan(&cs, res, &best);
  srsran_ue_cellsearch_free(&cs);
  if (n <= 0) {
    return -1;
  }
  // confirm with the PBCH, candidates (one per N_id_2) in PSR order: a carrier
  // can hold two cells, and the stronger PSS is not always the one whose PBCH
  // decodes. A 16-bit CRC over up to 40 frames x 4 SFN offsets x 3 port counts
  // passes by chance on ~1 EARFCN in 150: a second decode must give the same MIB.
  srsran_ue_mib_sync_t ue_mib;
  if (srsran_ue_mib_sync_init_multi(&ue_mib, recv_cb, rx.nof_rx, &rx)) {
    return -1;
  }
  int order[3] = {0, 1, 2};
  std::sort(order, order + 3, [&](int a, int b) { return res[a].psr > res[b].psr; });
  int pci = -1;
  for (int k = 0; k < 3 && pci < 0; k++) {
    const srsran_ue_cellsearch_result_t& r = res[order[k]];
    if (r.psr <= 0 || r.mode <= 0) {
      continue;
    }
    srsran_cell_t cell = {};
    cell.id            = r.cell_id;
    cell.cp            = r.cp;
    cell.frame_type    = r.frame_type;
    srsran_ue_mib_sync_set_cell(&ue_mib, cell);
    srsran_ue_sync_reset(&ue_mib.ue_sync);
    ue_mib.ue_sync.cfo_current_value       = r.cfo / 15000;
    ue_mib.ue_sync.cfo_is_copied           = true;
    ue_mib.ue_sync.cfo_correct_enable_find = true;
    srsran_sync_set_cfo_cp_enable(&ue_mib.ue_sync.sfind, false, 0);
    uint8_t  bch[SRSRAN_BCH_PAYLOAD_LEN], bch2[SRSRAN_BCH_PAYLOAD_LEN];
    uint32_t ports2 = 0;
    if (srsran_ue_mib_sync_decode(&ue_mib, 40, bch, &cell.nof_ports, nullptr) == 1) {
      srsran_ue_sync_reset(&ue_mib.ue_sync);
      // same bandwidth and PHICH config (the SFN bits after them differ)
      if (srsran_ue_mib_sync_decode(&ue_mib, 40, bch2, &ports2, nullptr) == 1 && ports2 == cell.nof_ports &&
          memcmp(bch, bch2, 6) == 0) {
        pci  = (int)cell.id;
        *psr = r.psr;
      }
    }
  }
  srsran_ue_mib_sync_free(&ue_mib);
  return pci;
}

// "scan <center_hz> <seconds> <gain> <earfcn_lo> <earfcn_hi> <offset_ppm> <log_prefix> [skip_mhz...]": capture, look
// for cells on every EARFCN the capture covers, decode the ones found. Answers
// "found <earfcn> <pci>" and "done <earfcn> <status>" per cell, then "scan done".
static void scan_command(rx_t& rx, const args_t& args, const std::string& line)
{
  std::istringstream in(line);
  std::string        word, prefix;
  double             center = 0, seconds = 0, ppm = 0;
  float              gain   = 0;
  int                lo = 0, hi = -1;
  in >> word >> center >> seconds >> gain >> lo >> hi >> ppm >> prefix;
  std::vector<double> skip_mhz; // carriers already read (e.g. B20 inside B28)
  double              x;
  while (in >> x) {
    skip_mhz.push_back(x);
  }
  if (prefix.empty() || !capture(rx, center, gain, seconds)) {
    printf("scan done (error)\n");
    return;
  }
  // usable band: the AD9361's filter is 0.8 x the rate; the PSS/SSS/PBCH need
  // the centre 1.08 MHz of a carrier
  double half = 0.4 * rx.hw_srate - 0.6e6;
  double t0   = now_s();
  rx.from_buf = true;
  struct hit_t {
    int   earfcn, pci;
    float psr;
  };
  std::vector<hit_t> hits;
  int                probed = 0;
  for (int e = lo; e <= hi && !go_exit; e++) {
    double dl = srsran_band_fd(e) * 1e6;
    if (dl <= 0 || fabs(dl - center) > half) {
      continue;
    }
    bool skip = false;
    for (double m : skip_mhz) {
      skip |= fabs(dl / 1e6 - m) < 0.35;
    }
    if (skip) {
      continue;
    }
    probed++;
    float psr = 0;
    int   pci = probe_earfcn(rx, e, center, dl * ppm * 1e-6, &psr);
    if (pci >= 0) {
      hits.push_back({e, pci, psr});
    }
  }
  // a carrier can also pass PSS/SSS and even the PBCH CRC a few raster points
  // (100-300 kHz) away: of hits within 3 EARFCNs keep the strongest
  std::vector<int> cells;
  for (size_t i = 0; i < hits.size(); i++) {
    bool best = true;
    for (size_t j = 0; j < hits.size(); j++) {
      if (j != i && abs(hits[j].earfcn - hits[i].earfcn) <= 3 &&
          (hits[j].psr > hits[i].psr || (hits[j].psr == hits[i].psr && j < i))) {
        best = false;
      }
    }
    printf("%s %d %d (PSR %.1f)\n", best ? "found" : "alias", hits[i].earfcn, hits[i].pci, hits[i].psr);
    if (best) {
      cells.push_back(hits[i].earfcn);
    }
  }
  printf("scan: %d EARFCNs probed, %zu cells, in %.1f s\n", probed, cells.size(), now_s() - t0);
  for (int e : cells) {
    std::string log = prefix + "." + std::to_string(e) + ".log";
    double      dl  = srsran_band_fd(e) * 1e6;
    const char* st  = run_carrier(rx, args, e, gain, dl * ppm * 1e-6, log.c_str(), center);
    printf("done %d %s\n", e, st);
  }
  rx.from_buf = false;
  printf("scan done (%.1f s)\n", now_s() - t0);
}

// "wide <center_hz> <seconds> <gain> <earfcn> <offset_hz> <log> [<earfcn> <offset_hz> <log> ...]"
static void wide_command(rx_t& rx, const args_t& args, const std::string& line)
{
  std::istringstream in(line);
  std::string        word;
  double             center = 0, seconds = 0;
  float              gain   = 0;
  in >> word >> center >> seconds >> gain;
  struct carrier_t {
    int         earfcn;
    double      offset;
    std::string log;
  };
  std::vector<carrier_t> carriers;
  carrier_t              c;
  while (in >> c.earfcn >> c.offset >> c.log) {
    carriers.push_back(c);
  }
  bool ok = !in.bad() && center > 0 && seconds > 0 && capture(rx, center, gain, seconds);
  double t0 = now_s();
  for (auto& k : carriers) {
    const char* status = "error";
    if (ok && !go_exit) {
      rx.from_buf = true;
      status      = run_carrier(rx, args, k.earfcn, gain, k.offset, k.log.c_str(), center);
      rx.from_buf = false;
    }
    printf("done %d %s\n", k.earfcn, status);
  }
  printf("wide: %zu carriers decoded from the capture in %.1f s\n", carriers.size(), now_s() - t0);
}

// "rec <path> <center_hz> <seconds> <gain>": capture and write the samples as
// int16 I/Q (SC16 Q11, what bladeRF-cli records) for gsm_decoder. Answers
// "recorded <path>" or "rec failed".
static void rec_command(rx_t& rx, const std::string& line)
{
  std::istringstream in(line);
  std::string        word, path;
  double             center = 0, seconds = 0;
  float              gain   = 0;
  in >> word >> path >> center >> seconds >> gain;
  if (path.empty() || center <= 0 || seconds <= 0 || !capture(rx, center, gain, seconds)) {
    printf("rec failed\n");
    return;
  }
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) {
    printf("rec failed\n");
    return;
  }
  std::vector<int16_t> out(2 * (1 << 16));
  bool                 ok = true;
  for (uint64_t pos = 0; pos < rx.buf_len && ok; pos += 1 << 16) {
    uint64_t len = std::min<uint64_t>(1 << 16, rx.buf_len - pos);
    for (uint64_t k = 0; k < 2 * len; k++) {
      float v = ((const float*)(rx.buf[0] + pos))[k] * 2048.0f;
      out[k]  = (int16_t)std::max(-2048.0f, std::min(2047.0f, v));
    }
    ok = fwrite(out.data(), sizeof(int16_t), 2 * len, f) == 2 * len;
  }
  ok &= fclose(f) == 0;
  if (ok) {
    printf("recorded %s\n", path.c_str());
  } else {
    printf("rec failed\n");
  }
}

int main(int argc, char** argv)
{
  args_t args;
  parse_args(args, argc, argv);
  wisdom_load();
  if (args.warmup) {
    warm_plans(args.nof_rx);
    return 0;
  }
  if (!args.daemon_prefix.empty()) {
    // daemon: commands arrive on <prefix>.in, answers go to <prefix>.out. Both FIFOs are
    // opened read/write so that clients coming and going never give EOF or SIGPIPE
    int in_fd  = open((args.daemon_prefix + ".in").c_str(), O_RDWR);
    int out_fd = open((args.daemon_prefix + ".out").c_str(), O_RDWR);
    if (in_fd < 0 || out_fd < 0) {
      fprintf(stderr, "cannot open %s.in / %s.out (mkfifo them first)\n", args.daemon_prefix.c_str(),
              args.daemon_prefix.c_str());
      return 1;
    }
    dup2(in_fd, 0);
    dup2(out_fd, 1);
    dup2(out_fd, 2); // libbladeRF / srsRAN errors reach the client too (it spots a lost SDR from them)
    setvbuf(stdin, nullptr, _IONBF, 0); // select() on fd 0 must see everything not yet read
    signal(SIGPIPE, SIG_IGN);
    FILE* pf = fopen((args.daemon_prefix + ".pid").c_str(), "w");
    if (pf) {
      fprintf(pf, "%d\n", (int)getpid());
      fclose(pf);
    }
  }
  setvbuf(stdout, nullptr, _IOLBF, 0); // line by line, also into a pipe
  srslog::init();
  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);
  srsran_use_standard_symbol_size(true);

  rx_t rx;
  rx.hw_srate = args.hw_srate;
  rx.nof_rx   = args.nof_rx;
  double t0   = now_s();
  if (srsran_rf_open_devname(&rx.rf, args.dev_name.empty() ? nullptr : args.dev_name.c_str(),
                             (char*)args.dev_args.c_str(), rx.nof_rx)) {
    fprintf(stderr, "Error opening RF device\n");
    printf("error opening the RF device\n");
    return 1;
  }
  if (rx.hw_srate > 0) {
    srsran_rf_set_rx_srate(&rx.rf, rx.hw_srate);
    srsran_rf_start_rx_stream(&rx.rf, false);
  }
  printf("ready (RF device opened in %.1f s)\n", now_s() - t0);

  int ret = 0;
  if (args.server) {
    char line[8192];
    while (!go_exit) {
      if (!args.daemon_prefix.empty()) {
        fd_set         fds;
        struct timeval tv = {(time_t)args.idle_s, 0};
        FD_ZERO(&fds);
        FD_SET(0, &fds);
        if (select(1, &fds, nullptr, nullptr, &tv) <= 0) {
          if (go_exit) {
            break;
          }
          printf("idle for %.0f s: closing the SDR\n", args.idle_s);
          break;
        }
      }
      if (!fgets(line, sizeof(line), stdin)) {
        break;
      }
      if (strncmp(line, "quit", 4) == 0) {
        break;
      }
      if (strncmp(line, "hello", 5) == 0) { // lets a client discard answers left by a previous one
        printf("hello\n");
        continue;
      }
      if (strncmp(line, "rec ", 4) == 0) {
        rec_command(rx, line);
        continue;
      }
      if (strncmp(line, "wide ", 5) == 0) {
        wide_command(rx, args, line);
        continue;
      }
      if (strncmp(line, "scan ", 5) == 0) {
        scan_command(rx, args, line);
        continue;
      }
      int    earfcn = -1;
      float  gain   = args.gain;
      double offset = 0;
      char   path[900] = "";
      if (sscanf(line, "%d %f %lf %899s", &earfcn, &gain, &offset, path) < 1 || earfcn < 0) {
        continue;
      }
      const char* status = run_carrier(rx, args, earfcn, gain, offset, path);
      printf("done %d %s\n", earfcn, status);
    }
  } else {
    const char* status = run_carrier(rx, args, args.earfcn, args.gain, args.freq_offset, args.log_file.c_str());
    ret                = strcmp(status, "sibs") == 0 || strcmp(status, "sib1") == 0 ? 0 : 2;
  }

  srsran_rf_stop_rx_stream(&rx.rf);
  srsran_rf_close(&rx.rf);
  wisdom_save();
  return ret;
}
