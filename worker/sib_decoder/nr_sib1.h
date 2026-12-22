// 5G NR SIB1 decoder (phase 2 of the NR path), header-only, used by nr_ssb_scan and nr_sib1_selftest.
//
// Input: a baseband capture (complex float, any sample rate that is a multiple of the common subcarrier
// spacing), the SSB that was found in it (frame timing, PCI, MIB) and the capture centre. Output: the
// decoded SIB1 (BCCH-DL-SCH message) as JSON plus PLMN, TAC and NCI.
//
// What srsRAN does not give us and is done here:
//  - CORESET0 table for {SSB, PDCCH} = {30, 30} kHz (Table 13-4) and the offset to the SSB
//  - SearchSpace0 timing (Table 13-11): which frames/slots/symbols carry the SIB1 PDCCH
//  - an OFDM demodulator for 15 and 30 kHz with the NR phase compensation (ue_dl_nr's own FFT is 15 kHz only)
//  - a first CORESET symbol other than 0 (worker/pdcch_start_symbol.patch adds coreset.start_symbol)
// Everything else (PDCCH search, DCI 1_0, PDSCH, LDPC) is srsRAN's ue_dl_nr.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fftw3.h>
#include <string>
#include <vector>

#include "srsran/asn1/rrc_nr.h"
#include "srsran/srsran.h"

namespace nr_sib1 {

struct Cs0 {
  uint8_t nrb, nsym, off;
};

// TS 38.213 Table 13-1 ({15,15} kHz) and Table 13-4 ({30,30} kHz), multiplexing pattern 1 only
static const Cs0 CS0_15_15[16] = {{24, 2, 0}, {24, 2, 2}, {24, 2, 4}, {24, 3, 0}, {24, 3, 2},  {24, 3, 4},
                                  {48, 1, 12}, {48, 1, 16}, {48, 2, 12}, {48, 2, 16}, {48, 3, 12}, {48, 3, 16},
                                  {96, 1, 38}, {96, 2, 38}, {96, 3, 38}, {0, 0, 0}};
static const Cs0 CS0_30_30[16] = {{24, 2, 0}, {24, 2, 1}, {24, 2, 2}, {24, 2, 3}, {24, 2, 4}, {24, 3, 0},
                                  {24, 3, 1}, {24, 3, 2}, {24, 3, 3}, {24, 3, 4}, {48, 1, 12}, {48, 1, 14},
                                  {48, 1, 16}, {48, 2, 12}, {48, 2, 14}, {48, 2, 16}};

// TS 38.213 Table 13-11, FR1, pattern 1: O, sets per slot, M = num/den, first symbol (255: 0 for even, N for odd SSB)
struct Ss0 {
  uint8_t O, sets, num, den, fsym;
};
static const Ss0 SS0[16] = {{0, 1, 1, 1, 0}, {0, 2, 1, 2, 255}, {2, 1, 1, 1, 0}, {2, 2, 1, 2, 255},
                            {5, 1, 1, 1, 0}, {5, 2, 1, 2, 255}, {7, 1, 1, 1, 0}, {7, 2, 1, 2, 255},
                            {0, 1, 2, 1, 0}, {5, 1, 2, 1, 0},   {0, 1, 1, 1, 1}, {0, 1, 1, 1, 2},
                            {2, 1, 1, 1, 1}, {2, 1, 1, 1, 2},   {5, 1, 1, 1, 1}, {5, 1, 1, 1, 2}};

struct In {
  const cf_t* x = nullptr; // capture
  size_t      n = 0;
  double      fs = 0, centre_hz = 0;  // sample rate and RF centre of the capture
  double      ssb_sc0_hz = 0;         // frequency of SSB subcarrier 0 (centre of the subcarrier)
  int         scs_ssb_khz = 30, scs_c_khz = 30;
  uint32_t    pci = 0, ssb_idx = 0, k_ssb = 0, cs0_idx = 0, ss0_idx = 0;
  bool        typeA_pos3 = false;
  double      frame_start = 0;        // sample index of the start of the frame that carries the SSB
  uint32_t    sfn = 0;                // SFN of that frame
  double      cfo_hz = 0;
  double      rot_hz = 0;             // digital rotation already applied to the capture (all frequencies here are true - rot_hz)
  int         force_slot = -1;        // self-test: only this slot of the frame, first symbol 0
  double      force_k_unit_hz = 0;    // self-test: use this unit for k_SSB instead of trying 15 kHz and scs_c
  bool        verbose = false;
  bool        si = false;             // after SIB1: collect the SI messages (SIB2-5...) of the whole capture
  bool        si_test = false;        // self-test: run the SI loop on SIB1 itself (SI indicator 0, accepts a SIB1 message)
};

struct SiSched {            // one SchedulingInfo of the SIB1
  uint32_t                 periodicity = 0; // frames
  bool                     broadcasting = true;
  std::vector<std::string> sibs;
};

struct SiMsg {              // one decoded SystemInformation message
  uint32_t                 sfn = 0, slot = 0;
  std::vector<std::string> types;           // "sib2", "sib3", ...
  std::vector<std::string> items;           // one JSON object per SIB: {"sib2":{...}}
};

struct SiSs {               // searchSpaceOtherSystemInformation (common, CORESET0) from the SIB1
  bool     valid = false;
  uint32_t period = 1, offset = 0, duration = 1; // slots
  uint16_t symbols = 0;     // bit i = a CORESET starts at symbol i
  uint8_t  cand[5] = {};    // candidates for AL 1, 2, 4, 8, 16
  uint32_t coreset = 0;
};

struct TimeRa {             // one pdsch-TimeDomainAllocationList entry of the SIB1
  uint32_t sliv = 0, k0 = 0;
  bool     typeB = false;
};

struct Out {
  bool        ok = false;
  std::string why;
  std::string json;          // BCCH-DL-SCH message as JSON (no blanks)
  std::string mcc, mnc;
  int64_t     tac = -1, nci = -1;
  uint32_t    sfn = 0, slot = 0, first_sym = 0, tries = 0;
  std::string geometry;      // which hypothesis worked
  std::vector<SiSched> si_sched;     // from the SIB1
  uint32_t             si_win_slots = 0;
  SiSs                 si_ss;
  int                  offset_to_point_a = -1; // SIB1 frequencyInfoDL.offsetToPointA (RBs of 15 kHz in FR1)
  std::vector<TimeRa>  pdsch_ra; // pdsch-ConfigCommon of the SIB1 (used for SI messages in a non-zero search space)
  int                  si_ss_id = 0; // searchSpaceOtherSystemInformation (only 0 = the SS0 occasions is implemented)
  std::vector<SiMsg>   si;
  uint32_t             si_tries = 0;
};

// bits of a fixed_bitstring (MSB first) as a number; srsRAN's to_number() computes ptr[i] << (i * 8u) in int, which
// sign-extends the 4th byte and loses the 5th: wrong for any NCI >= 2^31
template <class B>
static inline int64_t bits_to_number(const B& b)
{
  uint64_t v = 0;
  for (uint32_t i = 0; i < b.length(); i++) {
    v = (v << 1) | (b.get(b.length() - 1 - i) ? 1u : 0u); // get(): bit 0 is the last bit of the string
  }
  return (int64_t)v;
}

static inline uint32_t cp_len(uint32_t l_in_sf, int mu, double fs)
{
  const double sz    = fs / (15000.0 * (1 << mu));
  const bool   long_ = (l_in_sf % (7u << mu)) == 0;
  return (uint32_t)std::lround(144.0 * sz / 2048.0 + (long_ ? 16.0 * fs / 30.72e6 : 0.0));
}

// start of the CP of symbol l inside a subframe, in samples
static inline double symbol_cp_start_in_sf(uint32_t l, int mu, double fs)
{
  const double sz = fs / (15000.0 * (1 << mu));
  double       s  = 0;
  for (uint32_t k = 0; k < l; k++) {
    s += sz + cp_len(k, mu, fs);
  }
  return s;
}

// Frame start from the SSB: t_offset is the start of the CP of the first SSB symbol (srsRAN: PSS peak - CP)
static inline double frame_start_from_ssb(double t_offset, uint32_t l_first, bool half_frame, int scs_ssb_khz, double fs)
{
  const int      mu   = scs_ssb_khz == 15 ? 0 : 1;
  const uint32_t nsf  = 14u << mu;
  const uint32_t sf   = l_first / nsf + (half_frame ? 5 : 0);
  const uint32_t l    = l_first % nsf;
  return t_offset - (sf * fs / 1000.0 + symbol_cp_start_in_sf(l, mu, fs));
}

class Decoder
{
public:
  explicit Decoder(const In& in) : in_(in) {}
  ~Decoder() { cleanup(); }

  bool run(Out& out);

private:
  const In& in_;
  fftwf_plan plan_ = nullptr;
  cf_t*      fbuf_ = nullptr;
  cf_t*      fout_ = nullptr;
  cf_t*      grid_ = nullptr;
  cf_t*      dummy_ = nullptr;
  uint8_t*   data_ = nullptr;
  srsran_ue_dl_nr_t       ue_ = {};
  bool                    ue_ok_ = false;
  srsran_softbuffer_rx_t  sb_ = {};
  bool                    sb_ok_ = false;
  cf_t*                   saved_sf_ = nullptr;
  uint32_t sz_ = 0, N_ = 0, nrb_ = 0, r0_ = 2, sfn_dbg_ = 0;
  std::vector<TimeRa> pdsch_ra_;
  int      crb_cs_ = -1; // common RB index (point A = 0) of CORESET0's lowest RB, from the SIB1; -1 unknown
  bool     use_si_ss_ = false; // SI DCIs come from searchSpaceOtherSystemInformation != 0
  uint8_t  si_ss_cand_[5] = {};
  bool     si_stage_ = false; // second pass (SI messages) after SIB1 is known
  uint32_t want_sii_ = 0;   // system information indicator of the DCI to decode: 0 SIB1, 1 other SI
  int      only_ul_ = -1;   // >= 0: only this UL BWP size hypothesis (known after SIB1)
  int      good_ul_ = 0;
  double   cur_dt_ = 0;
  int      mu_ = 1;

  void cleanup();
  bool demod_slot(int64_t s0, uint32_t slot_in_sf, double f0);
  bool attempt(Out& out, const Cs0& cs, double f0, double k_unit_hz, uint32_t sfn_k, uint32_t slot_n, uint32_t first_sym,
               int64_t s0, const char* tag);
  bool try_pdcch_pdsch(Out& out, const Cs0& cs, const srsran_carrier_nr_t& carrier, uint32_t slot_n, uint32_t first_sym,
                       int64_t s0, double f0);
  bool decode_sib1(Out& out, const uint8_t* payload, uint32_t nbytes);
  bool decode_si_msg(Out& out, const uint8_t* payload, uint32_t nbytes, uint32_t sfn, uint32_t slot);
  void run_si(Out& out, const Cs0& cs, double f0, double unit, double dt, uint32_t first_sym, uint32_t n0, uint32_t parity);
};

inline void Decoder::cleanup()
{
  if (ue_ok_) {
    ue_.sf_symbols[0] = saved_sf_;
    srsran_ue_dl_nr_free(&ue_);
    ue_ok_ = false;
  }
  if (sb_ok_) {
    srsran_softbuffer_rx_free(&sb_);
    sb_ok_ = false;
  }
  if (plan_) {
    fftwf_destroy_plan(plan_);
    plan_ = nullptr;
  }
  if (fbuf_) fftwf_free(fbuf_), fbuf_ = nullptr;
  if (fout_) fftwf_free(fout_), fout_ = nullptr;
  free(grid_);
  grid_ = nullptr;
  free(dummy_);
  dummy_ = nullptr;
  free(data_);
  data_ = nullptr;
}

// OFDM demodulation of one slot into grid_ (14 symbols x 12*N subcarriers), shifted to the virtual carrier whose
// centre is f0, CFO removed, window offset and NR phase compensation applied.
inline bool Decoder::demod_slot(int64_t s0, uint32_t slot_in_sf, double f0)
{
  const double   rate   = (f0 - in_.centre_hz) + in_.cfo_hz; // baseband frequency to remove
  const uint32_t stride = 12 * N_;
  int64_t        pos    = s0;
  for (uint32_t l = 0; l < 14; l++) {
    const uint32_t cp   = cp_len(slot_in_sf * 14 + l, mu_, in_.fs);
    const int64_t  body = pos + cp;
    const uint32_t w    = cp / 2; // start the FFT window half a CP early
    const int64_t  st   = body - w;
    if (st < 0 || st + sz_ > in_.n) {
      return false;
    }
    for (uint32_t i = 0; i < sz_; i++) {
      const double cyc = std::fmod(rate * (double)(st + i) / in_.fs, 1.0);
      const double a   = -2.0 * M_PI * cyc;
      cf_t         ph;
      __real__ ph = (float)std::cos(a);
      __imag__ ph = (float)std::sin(a);
      fbuf_[i]    = in_.x[st + i] * ph;
    }
    fftwf_execute(plan_);
    // symbol phase compensation (TS 38.211 5.4): the carrier phase restarts at every symbol body
    const double cyc_c = std::fmod((f0 + in_.rot_hz) * (double)(body - s0) / in_.fs, 1.0); // true carrier frequency
    const double ac    = 2.0 * M_PI * cyc_c;
    const float  norm  = 1.0f / std::sqrt((float)sz_);
    cf_t*        o     = grid_ + (size_t)l * stride;
    for (uint32_t j = 0; j < stride; j++) {
      const int k   = (int)j - (int)(6 * N_);           // subcarrier relative to the carrier centre
      const uint32_t bin = k >= 0 ? (uint32_t)k : (uint32_t)((int)sz_ + k);
      const double a2 = ac + 2.0 * M_PI * (double)k * (double)w / (double)sz_; // window offset + compensation
      cf_t         ph;
      __real__ ph = (float)std::cos(a2);
      __imag__ ph = (float)std::sin(a2);
      o[j]        = fout_[bin] * ph * norm;
    }
    pos += sz_ + cp;
  }
  return true;
}

static inline bool all_zero(const uint8_t* p, uint32_t n)
{
  for (uint32_t i = 0; i < n; i++) {
    if (p[i]) return false;
  }
  return true;
}

inline bool Decoder::decode_sib1(Out& out, const uint8_t* payload, uint32_t nbytes)
{
  if (all_zero(payload, nbytes)) { // an all-zero block passes the LDPC CRC and unpacks as an empty message
    out.why = "zero_payload";
    return false;
  }
  asn1::cbit_ref                 bref(payload, nbytes);
  asn1::rrc_nr::bcch_dl_sch_msg_s msg;
  if (msg.unpack(bref) != asn1::SRSASN_SUCCESS) {
    out.why = "asn1_unpack_failed";
    return false;
  }
  if (msg.msg.type() != asn1::rrc_nr::bcch_dl_sch_msg_type_c::types::c1 ||
      msg.msg.c1().type() != asn1::rrc_nr::bcch_dl_sch_msg_type_c::c1_c_::types::sib_type1) {
    out.why = "not_sib1";
    if (in_.verbose) {
      fprintf(stderr, "PDSCH CRC ok but not a SIB1 (%u bytes):", nbytes);
      for (uint32_t i = 0; i < nbytes && i < 24; i++) fprintf(stderr, " %02x", payload[i]);
      fprintf(stderr, "\n");
    }
    return false;
  }
  asn1::json_writer jw;
  msg.to_json(jw);
  std::string s = jw.to_string();
  s.erase(std::remove(s.begin(), s.end(), '\n'), s.end());
  s.erase(std::remove(s.begin(), s.end(), '\t'), s.end());
  s.erase(std::remove(s.begin(), s.end(), ' '), s.end());
  out.json = s;
  const auto& sib1 = msg.msg.c1().sib_type1();
  if (sib1.si_sched_info_present) {
    const auto& si = sib1.si_sched_info;
    out.si_win_slots = si.si_win_len.to_number() ; // (the window length is in slots)
    for (uint32_t i = 0; i < si.sched_info_list.size(); i++) {
      const auto& sc = si.sched_info_list[i];
      SiSched    e;
      e.periodicity  = sc.si_periodicity.to_number();
      e.broadcasting = sc.si_broadcast_status == asn1::rrc_nr::sched_info_s::si_broadcast_status_opts::broadcasting;
      for (uint32_t j = 0; j < sc.sib_map_info.size(); j++) {
        std::string n = sc.sib_map_info[j].type.to_string(); // "sibType2" -> "sib2", as the SIB items are named
        if (n.compare(0, 7, "sibType") == 0) n = "sib" + n.substr(7);
        e.sibs.push_back(n);
      }
      out.si_sched.push_back(e);
    }
  }
  if (sib1.serving_cell_cfg_common_present) {
    const auto& pc = sib1.serving_cell_cfg_common.dl_cfg_common.init_dl_bwp.pdcch_cfg_common;
    if (pc.type() == asn1::setup_release_opts::setup && pc.setup().search_space_other_sys_info_present) {
      out.si_ss_id = pc.setup().search_space_other_sys_info;
      out.offset_to_point_a = sib1.serving_cell_cfg_common.dl_cfg_common.freq_info_dl.offset_to_point_a;
      const auto& pdc = sib1.serving_cell_cfg_common.dl_cfg_common.init_dl_bwp.pdsch_cfg_common;
      if (sib1.serving_cell_cfg_common.dl_cfg_common.init_dl_bwp.pdsch_cfg_common_present &&
          pdc.type() == asn1::setup_release_opts::setup) {
        const auto& tl = pdc.setup().pdsch_time_domain_alloc_list;
        for (uint32_t i = 0; i < tl.size() && i < SRSRAN_MAX_NOF_TIME_RA; i++) {
          TimeRa t;
          t.sliv  = tl[i].start_symbol_and_len;
          t.k0    = tl[i].k0_present ? tl[i].k0 : 0;
          t.typeB = tl[i].map_type == asn1::rrc_nr::pdsch_time_domain_res_alloc_s::map_type_opts::type_b;
          out.pdsch_ra.push_back(t);
        }
      }
      const auto& list = pc.setup().common_search_space_list;
      for (uint32_t i = 0; i < list.size() && out.si_ss_id != 0; i++) {
        const auto& ss = list[i];
        if (ss.search_space_id != out.si_ss_id) {
          continue;
        }
        using T = asn1::rrc_nr::search_space_s::monitoring_slot_periodicity_and_offset_c_::types;
        const auto& m = ss.monitoring_slot_periodicity_and_offset;
        SiSs&       q = out.si_ss;
        switch (m.type().value) {
#define SS_P(N) case T::sl##N: q.period = N; q.offset = m.sl##N(); q.valid = true; break;
          case T::sl1: q.period = 1; q.offset = 0; q.valid = true; break;
          SS_P(2) SS_P(4) SS_P(5) SS_P(8) SS_P(10) SS_P(16) SS_P(20) SS_P(40) SS_P(80) SS_P(160) SS_P(320) SS_P(640)
          SS_P(1280) SS_P(2560)
#undef SS_P
          default: break;
        }
        q.duration = ss.dur_present ? ss.dur : 1;
        q.coreset  = ss.ctrl_res_set_id_present ? ss.ctrl_res_set_id : 0;
        std::string b = ss.monitoring_symbols_within_slot.to_string();
        for (uint32_t k = 0; k < b.size() && k < 14; k++) {
          if (b[k] == '1') q.symbols |= (1u << k);
        }
        const auto& nc = ss.nrof_candidates;
        q.cand[0] = nc.aggregation_level1.to_number();
        q.cand[1] = nc.aggregation_level2.to_number();
        q.cand[2] = nc.aggregation_level4.to_number();
        q.cand[3] = nc.aggregation_level8.to_number();
        q.cand[4] = nc.aggregation_level16.to_number();
        if (q.coreset != 0 || !ss.monitoring_symbols_within_slot_present) q.valid = false; // only CORESET0 here
      }
    }
  }
  if (sib1.cell_access_related_info.plmn_id_list.size() > 0) {
    const auto& p = sib1.cell_access_related_info.plmn_id_list[0];
    if (p.plmn_id_list.size() > 0) {
      const auto& id = p.plmn_id_list[0];
      for (int i = 0; i < 3; i++) out.mcc += (char)('0' + id.mcc[i]);
      for (uint32_t i = 0; i < id.mnc.size(); i++) out.mnc += (char)('0' + id.mnc[i]);
    }
    if (p.tac_present) out.tac = bits_to_number(p.tac);
    out.nci = bits_to_number(p.cell_id);
  }
  return true;
}

inline bool Decoder::decode_si_msg(Out& out, const uint8_t* payload, uint32_t nbytes, uint32_t sfn, uint32_t slot)
{
  if (all_zero(payload, nbytes)) {
    return false;
  }
  asn1::cbit_ref                  bref(payload, nbytes);
  asn1::rrc_nr::bcch_dl_sch_msg_s msg;
  if (msg.unpack(bref) != asn1::SRSASN_SUCCESS || msg.msg.type() != asn1::rrc_nr::bcch_dl_sch_msg_type_c::types::c1) {
    return false;
  }
  SiMsg m;
  m.sfn  = sfn;
  m.slot = slot;
  auto compact = [](asn1::json_writer& jw) {
    std::string s = jw.to_string();
    s.erase(std::remove(s.begin(), s.end(), '\n'), s.end());
    s.erase(std::remove(s.begin(), s.end(), '\t'), s.end());
    s.erase(std::remove(s.begin(), s.end(), ' '), s.end());
    return s;
  };
  if (msg.msg.c1().type() == asn1::rrc_nr::bcch_dl_sch_msg_type_c::c1_c_::types::sys_info) {
    auto& si = msg.msg.c1().sys_info();
    if (si.crit_exts.type() != asn1::rrc_nr::sys_info_s::crit_exts_c_::types::sys_info) {
      return false;
    }
    auto& ies = si.crit_exts.sys_info();
    for (uint32_t i = 0; i < ies.sib_type_and_info.size(); i++) {
      asn1::json_writer jw;
      ies.sib_type_and_info[i].to_json(jw);
      m.types.push_back(ies.sib_type_and_info[i].type().to_string());
      m.items.push_back(compact(jw));
    }
  } else if (in_.si_test && msg.msg.c1().type() == asn1::rrc_nr::bcch_dl_sch_msg_type_c::c1_c_::types::sib_type1) {
    asn1::json_writer jw;
    msg.to_json(jw);
    m.types.push_back("sib1");
    m.items.push_back(compact(jw));
  } else {
    return false;
  }
  // the same message comes round every period: keep the first copy of each combination of SIBs
  for (const auto& o : out.si) {
    if (o.types == m.types) {
      return true;
    }
  }
  out.si.push_back(m);
  return true;
}

inline bool Decoder::try_pdcch_pdsch(Out& out, const Cs0& cs, const srsran_carrier_nr_t& carrier, uint32_t slot_n,
                                     uint32_t first_sym, int64_t s0, double f0)
{
  const uint32_t slot_in_sf = slot_n % (1u << mu_);
  if (!demod_slot(s0, slot_in_sf, f0)) {
    return false;
  }
  const uint32_t stride = 12 * N_;

  // initial UL BWP size is unknown before SIB1 and decides the padding of DCI 1_0: try the usual ones
  static const uint32_t UL_BW[] = {0, 24, 25, 51, 52, 79, 106, 133, 162, 217, 245, 273};
  for (uint32_t ul : UL_BW) {
    if (only_ul_ >= 0 && (int)ul != only_ul_) {
      continue;
    }
    const uint32_t ulbw = ul ? ul : cs.nrb;

    srsran_pdcch_cfg_nr_t pdcch = {};
    pdcch.coreset_present[0]    = true;
    srsran_coreset_t& c         = pdcch.coreset[0];
    c.id                        = 0;
    c.duration                  = cs.nsym;
    c.offset_rb                 = r0_;
    c.start_symbol              = first_sym;
    c.mapping_type              = srsran_coreset_mapping_type_interleaved;
    c.reg_bundle_size           = srsran_coreset_bundle_size_n6;
    c.interleaver_size          = srsran_coreset_bundle_size_n2;
    c.precoder_granularity      = srsran_coreset_precoder_granularity_reg_bundle;
    c.shift_index               = carrier.pci;
    for (uint32_t i = 0; i < SRSRAN_CORESET_FREQ_DOMAIN_RES_SIZE; i++) {
      c.freq_resources[i] = i < cs.nrb / 6;
    }
    pdcch.search_space_present[0]  = true;
    srsran_search_space_t& ss      = pdcch.search_space[0];
    ss.id                          = 0;
    ss.coreset_id                  = 0;
    ss.type                        = si_stage_ && use_si_ss_ ? srsran_search_space_type_common_0A : srsran_search_space_type_common_0;
    ss.formats[0]                  = srsran_dci_format_nr_0_0;
    ss.formats[1]                  = srsran_dci_format_nr_1_0;
    ss.nof_formats                 = 2;
    static const uint32_t want[5]  = {0, 0, 4, 2, 1}; // TS 38.213 Table 10.1-1, Type0-PDCCH: AL 4/8/16 -> 4/2/1
    for (uint32_t L = 0; L < SRSRAN_SEARCH_SPACE_NOF_AGGREGATION_LEVELS_NR; L++) {
      // SI stage: the configured candidates and, in case one is mis-read or mis-placed, up to 2 of every level
      const int w = si_stage_ && use_si_ss_ ? std::max<int>(si_ss_cand_[L], L < 1 ? 0 : 2) : (int)want[L];
      ss.nof_candidates[L] = std::min(w, (int)srsran_pdcch_nr_max_candidates_coreset(&c, L));
    }
    srsran_dci_cfg_nr_t dci_cfg = {};
    dci_cfg.coreset0_bw         = cs.nrb;
    dci_cfg.bwp_dl_initial_bw   = cs.nrb;
    dci_cfg.bwp_dl_active_bw    = cs.nrb;
    dci_cfg.bwp_ul_initial_bw   = ulbw;
    dci_cfg.bwp_ul_active_bw    = ulbw;
    dci_cfg.monitor_common_0_0  = true;
    dci_cfg.monitor_0_0_and_1_0 = true;
    if (srsran_ue_dl_nr_set_pdcch_config(&ue_, &pdcch, &dci_cfg) < SRSRAN_SUCCESS) {
      continue;
    }

    srsran_slot_cfg_t slot = {};
    slot.idx               = slot_n;
    // the PDCCH code expects the CORESET to start at symbol 0 of the grid it gets
    ue_.sf_symbols[0] = grid_ + (size_t)first_sym * stride;
    out.tries++;
    srsran_dmrs_pdcch_estimate(&ue_.dmrs_pdcch[0], &slot, ue_.sf_symbols[0]);
    srsran_dci_dl_nr_t dci = {};
    int nd = srsran_ue_dl_nr_find_dl_dci(&ue_, &slot, SRSRAN_SIRNTI, srsran_rnti_type_si, &dci, 1);
    ue_.sf_symbols[0] = grid_;
    if (in_.verbose && ul == 0) {
      // best PDCCH DMRS correlation among the candidates of this attempt (0.5+ = a real PDCCH is there)
      float best = 0, epre = -99;
      for (uint32_t i = 0; i < ue_.pdcch_info_count; i++) {
        if (ue_.pdcch_info[i].measure.norm_corr > best) {
          best = ue_.pdcch_info[i].measure.norm_corr;
          epre = ue_.pdcch_info[i].measure.epre_dBfs;
        }
      }
      fprintf(stderr, "try slot %u (sfn %u) sym %u: best DMRS corr %.2f epre %.1f dBfs, %d DCI\n", slot_n, sfn_dbg_, first_sym,
              best, epre, nd);
    }
    if (in_.verbose && si_stage_ && ul == (uint32_t)std::max(only_ul_, 0)) {
      // SI pass: every PDCCH candidate with a DMRS that correlates (AL, first CCE, correlation, EVM, CRC)
      for (uint32_t i = 0; i < ue_.pdcch_info_count; i++) {
        const auto& pi = ue_.pdcch_info[i];
        if (pi.measure.norm_corr > 0.3f) {
          // residual (if the upper 8 bits are 0, the polar decoding was right): RNTI = 0xFFFF xor the low 16 bits
          const uint32_t rs = pi.result.crc_residual;
          fprintf(stderr, "  cand slot %u sym %u AL%u cce %u: corr %.2f epre %.1f evm %.2f crc %d bits %u residual %06x%s\n", slot_n,
                  first_sym, 1u << pi.dci_ctx.location.L, pi.dci_ctx.location.ncce, pi.measure.norm_corr, pi.measure.epre_dBfs,
                  pi.result.evm, (int)pi.result.crc, pi.nof_bits, rs, "");
          if (!pi.result.crc && (rs >> 16) == 0) {
            fprintf(stderr, "    -> upper CRC bits agree: the RNTI of this PDCCH is probably 0x%04x\n", (0xFFFFu ^ rs) & 0xFFFFu);
          }
        }
      }
    }
    if (nd < 1 && in_.verbose && si_stage_) {
      // diagnostic: is the PDCCH of this occasion a paging DCI (P-RNTI) rather than an SI one?
      srsran_dci_dl_nr_t pdci = {};
      ue_.sf_symbols[0]       = grid_ + (size_t)first_sym * stride;
      int np                  = srsran_ue_dl_nr_find_dl_dci(&ue_, &slot, SRSRAN_PRNTI, srsran_rnti_type_p, &pdci, 1);
      ue_.sf_symbols[0]       = grid_;
      if (np > 0) {
        char str[512] = {};
        srsran_dci_dl_nr_to_str(&ue_.dci, &pdci, str, sizeof(str));
        fprintf(stderr, "  P-RNTI DCI at slot %u sym %u: %s\n", slot_n, first_sym, str);
      }
    }
    if (nd < 1) {
      continue;
    }
    if (in_.verbose) {
      char str[512] = {};
      srsran_dci_dl_nr_to_str(&ue_.dci, &dci, str, sizeof(str));
      fprintf(stderr, "DCI (ul_bw %u): %s\n", ulbw, str);
    }
    if (dci.sii != want_sii_) {
      continue; // SIB1 and other system information have separate passes
    }

    srsran_sch_hl_cfg_nr_t hl = {};
    hl.typeA_pos              = in_.typeA_pos3 ? srsran_dmrs_sch_typeA_pos_3 : srsran_dmrs_sch_typeA_pos_2;
    if (si_stage_ && use_si_ss_) { // SI-RNTI in a type 0A search space: TS 38.214 Table 5.1.2.1.1-1 row 2
      hl.nof_common_time_ra = std::min<uint32_t>((uint32_t)pdsch_ra_.size(), SRSRAN_MAX_NOF_TIME_RA);
      for (uint32_t i = 0; i < hl.nof_common_time_ra; i++) {
        hl.common_time_ra[i].sliv         = pdsch_ra_[i].sliv;
        hl.common_time_ra[i].k            = pdsch_ra_[i].k0;
        hl.common_time_ra[i].mapping_type = pdsch_ra_[i].typeB ? srsran_sch_mapping_type_B : srsran_sch_mapping_type_A;
      }
    }
    srsran_sch_cfg_nr_t cfg   = {};
    if (srsran_ra_dl_dci_to_grant_nr(&carrier, &slot, &hl, &dci, &cfg, &cfg.grant) < SRSRAN_SUCCESS) {
      continue;
    }
    // srsRAN takes the grant's S/L from hl.typeA_pos but never copies it to the DMRS config: without this a
    // 'pos3' cell (DMRS at symbol 3, PDSCH from symbol 3) gets its DMRS at symbol 2 and the RE counts disagree
    cfg.dmrs.typeA_pos = hl.typeA_pos;
    if (si_stage_ && use_si_ss_ && crb_cs_ >= 0) {
      // TS 38.211 7.4.1.1.2: the DMRS sequence is indexed from CORESET0's lowest RB only for the PDSCH of a Type0-PDCCH
      // search space (SIB1); every other SI message counts from common RB 0. srsRAN subtracts reference_point_k_rb
      // from the grid RB index (grid RB r0_ = CORESET0 start), so a negative value adds the CRB offset.
      cfg.dmrs.reference_point_k_rb = (uint32_t)((int)r0_ - crb_cs_);
    }
    srsran_softbuffer_rx_reset(&sb_);
    cfg.grant.tb[0].softbuffer.rx = &sb_;
    srsran_pdsch_res_nr_t res     = {};
    res.tb[0].payload             = data_;
    if (srsran_ue_dl_nr_decode_pdsch(&ue_, &slot, &cfg, &res) < SRSRAN_SUCCESS) {
      continue;
    }
    if (!res.tb[0].crc) {
      if (in_.verbose)
        fprintf(stderr, "PDSCH CRC fail (tbs %u) S=%u L=%u k=%u map=%c typeA_pos=%d add_pos=%d mcs=%u rv=%u nof_re=%u evm=%.2f\n",
                cfg.grant.tb[0].tbs, cfg.grant.S, cfg.grant.L, cfg.grant.k, cfg.grant.mapping == srsran_sch_mapping_type_A ? 'A' : 'B',
                (int)cfg.dmrs.typeA_pos, (int)cfg.dmrs.additional_pos, cfg.grant.tb[0].mcs, cfg.grant.tb[0].rv,
                cfg.grant.tb[0].nof_re, res.evm[0]);
      continue;
    }
    out.slot      = slot_n;
    out.first_sym = first_sym;
    if (!si_stage_) {
      if (decode_sib1(out, data_, cfg.grant.tb[0].tbs / 8)) {
        good_ul_ = (int)ul;
        return true;
      }
    } else if (decode_si_msg(out, data_, cfg.grant.tb[0].tbs / 8, sfn_dbg_, slot_n)) {
      return true;
    }
  }
  return false;
}

inline bool Decoder::attempt(Out& out, const Cs0& cs, double f0, double k_unit_hz, uint32_t sfn_k, uint32_t slot_n,
                             uint32_t first_sym, int64_t s0, const char* tag)
{
  srsran_carrier_nr_t carrier = {};
  carrier.pci                 = in_.pci;
  carrier.dl_center_frequency_hz = f0;
  carrier.ssb_center_freq_hz  = in_.ssb_sc0_hz + 120.0 * in_.scs_ssb_khz * 1e3;
  carrier.scs                 = mu_ == 0 ? srsran_subcarrier_spacing_15kHz : srsran_subcarrier_spacing_30kHz;
  carrier.nof_prb             = N_;
  carrier.max_mimo_layers     = 1;
  if (srsran_ue_dl_nr_set_carrier(&ue_, &carrier) < SRSRAN_SUCCESS) {
    return false;
  }
  sfn_dbg_ = sfn_k;
  if (try_pdcch_pdsch(out, cs, carrier, slot_n, first_sym, s0, f0)) {
    out.sfn = sfn_k;
    char b[96];
    snprintf(b, sizeof(b), "%s k_unit=%.0f kHz slot=%u sym=%u", tag, k_unit_hz / 1e3, slot_n, first_sym);
    out.geometry = b;
    return true;
  }
  return false;
}

// After SIB1: the geometry is known (unit of k_SSB, timing, UL BWP size), so every SS0 occasion of the capture is
// tried with that single hypothesis and the DCIs with the SI indicator set are decoded. Which SI message sits in which
// window does not matter here: all of them are kept (first copy of each combination of SIBs). If the SI messages the
// SIB1 announces are not all found, the frame length is stretched/shrunk by the CFO/carrier ratio (a bladeRF's LO and
// sample clock share one reference), because over a second or more the clock error moves the slots by about a CP.
inline void Decoder::run_si(Out& out, const Cs0& cs, double f0, double unit, double dt, uint32_t first_sym, uint32_t n0,
                            uint32_t parity)
{
  si_stage_ = true;
  ue_.pdcch_dmrs_corr_thr = 0.2f; // srsRAN skips candidates below 0.5; a wide AL8 over a changing precoder correlates at ~0.4 (CRC filters)
  const std::string geometry_sib1 = out.geometry;
  const uint32_t sfn_sib1 = out.sfn, slot_sib1 = out.slot, sym_sib1 = out.first_sym;
  want_sii_ = in_.si_test ? 0 : 1;
  only_ul_  = good_ul_;
  const double   slot_len    = in_.fs / 1000.0 / (1 << mu_);
  const double   frame_len   = in_.fs / 100.0;
  const uint32_t nslot_frame = 10u << mu_;
  size_t         expected    = 0;
  for (const auto& e : out.si_sched) {
    expected += e.broadcasting ? 1 : 0;
  }
  const SiSs&  sss    = out.si_ss;
  if (out.si_ss_id != 0 && sss.valid && !in_.si_test) {
    use_si_ss_ = true;
    pdsch_ra_  = out.pdsch_ra;
    // pointA = (CRB containing SSB subcarrier 0) - offsetToPointA * 12 * 15 kHz; CORESET0 starts cs.off RBs below that CRB
    crb_cs_ = out.offset_to_point_a >= 0
                  ? (int)std::lround(out.offset_to_point_a * 15.0 / in_.scs_c_khz) - (int)cs.off
                  : -1;
    for (int i = 0; i < 5; i++) si_ss_cand_[i] = sss.cand[i];
  }
  const double drift = in_.centre_hz > 0 ? in_.cfo_hz / in_.centre_hz : 0.0;
  const int    kmax  = (int)std::ceil((double)in_.n / frame_len) + 2;
  for (double e : {0.0, drift, -drift}) {
    if (e != 0.0 && (in_.si_test || (expected > 0 && out.si.size() >= expected))) {
      break;
    }
    const double fl = frame_len * (1.0 + e);
    for (int k = -kmax; k <= kmax; k++) {
      const double fs_k = in_.frame_start + dt + k * fl;
      if (fs_k < 0 || fs_k + fl > (double)in_.n + slot_len) {
        continue;
      }
      const uint32_t sfn_k = (uint32_t)(((int64_t)in_.sfn + k) % 1024 + 1024) % 1024;
      if (use_si_ss_) {
        // monitoring occasions of the configured search space (TS 38.213 10.1): slot n of frame f when
        // (f * slots_per_frame + n - offset) mod period < duration, in the symbols of the bitmap
        for (uint32_t slot_n = 0; slot_n < nslot_frame; slot_n++) {
          const uint64_t abs = (uint64_t)sfn_k * nslot_frame + slot_n;
          if (((abs + sss.period * 8 - sss.offset) % sss.period) >= sss.duration) {
            continue;
          }
          const int64_t s0 = (int64_t)std::llround(fs_k + slot_n * slot_len);
          if (s0 < 0 || s0 + (int64_t)slot_len + sz_ > (int64_t)in_.n) {
            continue;
          }
          for (uint32_t sym = 0; sym < 14; sym++) {
            if (!(sss.symbols & (1u << sym)) || sym + cs.nsym > 14) {
              continue;
            }
            out.si_tries++;
            attempt(out, cs, f0, unit, sfn_k, slot_n, sym, s0, "si");
          }
        }
        continue;
      }
      if ((sfn_k % 2) != parity) {
        continue;
      }
      for (uint32_t d = 0; d < 2; d++) {
        const uint32_t slot_n = (n0 + d) % nslot_frame;
        const int64_t  s0     = (int64_t)std::llround(fs_k + slot_n * slot_len);
        if (s0 < 0 || s0 + (int64_t)slot_len + sz_ > (int64_t)in_.n) {
          continue;
        }
        out.si_tries++;
        attempt(out, cs, f0, unit, sfn_k, slot_n, first_sym, s0, "si");
      }
    }
  }
  out.geometry = geometry_sib1; // the SIB1 geometry, not the last SI message's
  out.sfn = sfn_sib1;
  out.slot = slot_sib1;
  out.first_sym = sym_sib1;
}

inline bool Decoder::run(Out& out)
{
  if (in_.scs_c_khz != 15 && in_.scs_c_khz != 30) {
    out.why = "scs_common_unsupported";
    return false;
  }
  mu_ = in_.scs_c_khz == 15 ? 0 : 1;
  const double scs_c = in_.scs_c_khz * 1e3;
  Cs0 cs = {};
  if (in_.scs_ssb_khz == 15 && in_.scs_c_khz == 15) {
    cs = CS0_15_15[in_.cs0_idx & 15];
  } else if (in_.scs_ssb_khz == 30 && in_.scs_c_khz == 30) {
    cs = CS0_30_30[in_.cs0_idx & 15];
  } else {
    out.why = "coreset0_table_unsupported";
    return false;
  }
  if (cs.nrb == 0) {
    out.why = "coreset0_reserved";
    return false;
  }
  if (in_.force_slot < 0 && in_.k_ssb > 23) {
    out.why = "no_coreset0 (k_ssb>23: SIB1 is not sent with this SSB)";
    return false;
  }
  nrb_ = cs.nrb;
  N_   = nrb_ + 2 * r0_;
  sz_  = (uint32_t)std::lround(in_.fs / scs_c);
  if (std::fabs(sz_ * scs_c - in_.fs) > 1.0 || N_ * 12 > 0.9 * sz_) {
    out.why = "sample_rate_unusable";
    return false;
  }

  // buffers and srsRAN objects
  fbuf_ = (cf_t*)fftwf_malloc(sizeof(cf_t) * sz_);
  fout_ = (cf_t*)fftwf_malloc(sizeof(cf_t) * sz_);
  plan_ = fftwf_plan_dft_1d((int)sz_, (fftwf_complex*)fbuf_, (fftwf_complex*)fout_, FFTW_FORWARD, FFTW_ESTIMATE);
  grid_ = srsran_vec_cf_malloc((size_t)14 * 12 * N_);
  data_ = srsran_vec_u8_malloc(SRSRAN_SLOT_MAX_NOF_BITS_NR);
  dummy_ = srsran_vec_cf_malloc(SRSRAN_SF_LEN_PRB(N_));
  if (!plan_ || !grid_ || !data_ || !dummy_) {
    out.why = "alloc_failed";
    return false;
  }
  srsran_ue_dl_nr_args_t args = {};
  args.nof_rx_antennas        = 1;
  args.nof_max_prb            = N_;
  // srsRAN skips PDCCH candidates whose DMRS correlation is below 0.5; weak cells and wide ALs sit at 0.2-0.4 (the DCI CRC
  // filters the false ones). On air (641376): SIB1 4/10 with 0.5, 9/10 with 0.2 on the same captures
  args.pdcch_dmrs_corr_thr    = 0.2f;
  cf_t* input[SRSRAN_MAX_PORTS] = {dummy_};
  if (srsran_ue_dl_nr_init(&ue_, input, &args) < SRSRAN_SUCCESS) {
    out.why = "ue_dl_init_failed";
    return false;
  }
  ue_ok_    = true;
  saved_sf_ = ue_.sf_symbols[0];
  ue_.sf_symbols[0] = grid_;
  if (srsran_softbuffer_rx_init_guru(&sb_, SRSRAN_SCH_NR_MAX_NOF_CB_LDPC, SRSRAN_LDPC_MAX_LEN_ENCODED_CB) <
      SRSRAN_SUCCESS) {
    out.why = "softbuffer_failed";
    return false;
  }
  sb_ok_ = true;

  // geometry hypotheses: unit of k_SSB (15 kHz in FR1 per TS 38.211 7.4.3.1; scs_common as a fallback)
  std::vector<double> units;
  if (in_.force_k_unit_hz > 0) {
    units.push_back(in_.force_k_unit_hz);
  } else {
    units.push_back(15e3);
    if (std::fabs(scs_c - 15e3) > 1) units.push_back(scs_c);
  }

  const double slot_len = in_.fs / 1000.0 / (1 << mu_);
  const double frame_len = in_.fs / 100.0;
  const uint32_t nslot_frame = 10u << mu_;

  // SearchSpace0 timing
  const Ss0& ss0 = SS0[in_.ss0_idx & 15];
  const uint32_t m_i = (in_.ssb_idx * ss0.num) / ss0.den;
  const uint32_t o_m = ss0.O * (1u << mu_) + m_i;
  const uint32_t n0 = o_m % nslot_frame;
  const uint32_t sfn_parity = ((o_m / nslot_frame) % 2);
  uint32_t first_sym = ss0.fsym;
  if (ss0.fsym == 255) {
    first_sym = (in_.ssb_idx % 2 == 0) ? 0 : cs.nsym;
  }

  for (double unit : units) {
    // lowest RB of CORESET0 and the virtual carrier around it
    const double crb_low = in_.ssb_sc0_hz - unit * in_.k_ssb;
    const double f_cs    = crb_low - (double)cs.off * 12.0 * scs_c;
    const double pointA  = f_cs - (double)r0_ * 12.0 * scs_c;
    const double f0      = pointA + 6.0 * N_ * scs_c;
    char tag[32];
    snprintf(tag, sizeof(tag), "cs0=%u,ss0=%u", in_.cs0_idx, in_.ss0_idx);

    if (in_.force_slot >= 0) {
      const int64_t s0 = (int64_t)std::llround(in_.frame_start + in_.force_slot * slot_len);
      if (attempt(out, cs, f0, unit, in_.sfn, (uint32_t)in_.force_slot, 0, s0, tag)) {
        out.ok = true;
        if (in_.si) {
          run_si(out, cs, f0, unit, 0.0, 0, n0, sfn_parity);
        }
        return true;
      }
      continue;
    }
    // timing hypotheses: t_offset as srsRAN defines it (start of the CP), or one CP earlier / later
    const double cp_n = 144.0 * sz_ / 2048.0;
    for (double dt : {0.0, -cp_n, cp_n}) {
    const int kmax = (int)std::ceil((double)in_.n / frame_len) + 2;
    for (int k = -kmax; k <= kmax; k++) { // frames before the SSB's one as well: the SSB can come late in the capture
      const double fs_k = in_.frame_start + dt + k * frame_len;
      if (fs_k < 0 || fs_k + frame_len > (double)in_.n + slot_len) {
        continue;
      }
      const uint32_t sfn_k = (uint32_t)(((int64_t)in_.sfn + k) % 1024 + 1024) % 1024;
      if ((sfn_k % 2) != sfn_parity) {
        continue;
      }
      const uint32_t nm = (ss0.sets == 1 && ss0.fsym <= 2) ? 2 : 2; // slots n0 and n0+1
      for (uint32_t d = 0; d < nm; d++) {
        const uint32_t slot_n = (n0 + d) % nslot_frame;
        const int64_t  s0     = (int64_t)std::llround(fs_k + slot_n * slot_len);
        if (s0 < 0 || s0 + (int64_t)slot_len + sz_ > (int64_t)in_.n) {
          continue;
        }
        if (attempt(out, cs, f0, unit, sfn_k, slot_n, first_sym, s0, dt == 0.0 ? tag : (dt < 0 ? "dt-cp" : "dt+cp"))) {
          out.ok = true;
          if (in_.si) {
            run_si(out, cs, f0, unit, dt, first_sym, n0, sfn_parity);
          }
          return true;
        }
      }
    }
    }
  }
  if (out.why.empty()) {
    out.why = out.tries ? "no_sib1_found" : "no_slot_in_capture";
  }
  return false;
}

} // namespace nr_sib1
