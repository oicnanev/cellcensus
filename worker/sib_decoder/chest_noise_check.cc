// chest_noise_check: does rsrp - 1.25 * noise_estimate of srsran_chest_dl recover the pilot power at low SNR?
// (README decision 82). Synthetic CRS grid from srsran_enb_dl_put_base + complex Gaussian noise of known power,
// 20 subframes per SNR, flat channel (argument 0) or a 2-tap channel (argument 1). Not built into the image; build
// against a srsRAN_4G build tree:
//   g++ -O2 -std=c++14 -I<srsRAN>/lib/include -I<build>/lib/include chest_noise_check.cc -o chest_noise_check \
//       -Wl,--start-group -lsrsran_phy -lsrsran_common -lsrslog -Wl,--end-group -lfftw3f -lmbedcrypto -lpthread -lm
// prints per true SNR: raw RSRP and noise-corrected RSRP, both in dB relative to the true pilot power, and the
// noise estimate relative to the true noise power (0.8 for a flat channel).
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <complex>
#include <random>
#include <vector>
extern "C" {
#include "srsran/srsran.h"
}
int main(int argc, char** argv)
{
  int multipath = argc > 1 ? atoi(argv[1]) : 0;
  srsran_cell_t cell = {};
  cell.nof_prb = 50; cell.nof_ports = 1; cell.id = 100; cell.cp = SRSRAN_CP_NORM; cell.phich_length = SRSRAN_PHICH_NORM; cell.phich_resources = SRSRAN_PHICH_R_1;
  cf_t* buf[SRSRAN_MAX_PORTS] = {};
  srsran_enb_dl_t enb = {};
  buf[0] = (cf_t*)srsran_vec_cf_malloc(SRSRAN_SF_LEN_PRB(100));
  if (srsran_enb_dl_init(&enb, buf, 100) || srsran_enb_dl_set_cell(&enb, cell)) { fprintf(stderr, "enb init\n"); return 1; }
  srsran_chest_dl_t chest = {};
  if (srsran_chest_dl_init(&chest, 100, 1)) { fprintf(stderr, "chest init\n"); return 1; }
  if (srsran_chest_dl_set_cell(&chest, cell)) return 1;
  srsran_chest_dl_res_t res = {};
  srsran_chest_dl_res_init(&res, 100);
  srsran_chest_dl_cfg_t cfg = {};
  cfg.filter_type = SRSRAN_CHEST_FILTER_GAUSS; cfg.filter_coef[0] = 4; cfg.filter_coef[1] = 1.0f;
  cfg.noise_alg = SRSRAN_NOISE_ALG_REFS; cfg.estimator_alg = SRSRAN_ESTIMATOR_ALG_AVERAGE;
  uint32_t nre = cell.nof_prb * SRSRAN_NRE, nsym = 14, n = nre * nsym;
  std::mt19937 gen(7); std::normal_distribution<float> nd(0, 1);
  printf("multipath=%d  snr_true_dB  rsrp_raw/sig_dB  noise_est/sigma2  corrected(k=1.25)/sig_dB\n", multipath);
  for (double snr_db = 30; snr_db >= -12; snr_db -= 3) {
    double raw = 0, noi = 0; int cnt = 0; double sig_ref = 0;
    for (int run = 0; run < 20; run++) {
      srsran_dl_sf_cfg_t sf = {}; sf.tti = 3 + 10 * run; sf.sf_type = SRSRAN_SF_NORM;
      for (uint32_t p = 0; p < 1; p++) srsran_vec_cf_zero(enb.sf_symbols[p], n);
      srsran_enb_dl_put_base(&enb, &sf);
      std::vector<cf_t> in(n);
      // pilot power from the clean grid
      double ps = 0; int np = 0;
      cf_t pil[2000]; np = srsran_refsignal_cs_nof_re(&enb.csr_signal, &sf, 0);
      srsran_refsignal_cs_get_sf(&enb.csr_signal, &sf, 0, enb.sf_symbols[0], pil);
      for (int i = 0; i < np; i++) ps += std::norm(*(std::complex<float>*)&pil[i]);
      ps /= np; sig_ref = ps;
      double s2 = ps / pow(10.0, snr_db / 10.0);
      for (uint32_t s = 0; s < nsym; s++)
        for (uint32_t k = 0; k < nre; k++) {
          std::complex<float> x = *(std::complex<float>*)&enb.sf_symbols[0][s * nre + k];
          if (multipath) x *= std::complex<float>(1, 0) + 0.5f * std::polar(1.0f, -2.0f * (float)M_PI * k * 3.0f / 600.0f);
          x += std::sqrt((float)s2 / 2) * std::complex<float>(nd(gen), nd(gen));
          in[s * nre + k] = *(cf_t*)&x;
        }
      if (multipath) { /* pilot power changes with |H|^2 (mean 1.25): rescale the reference below */ }
      cf_t* inp[SRSRAN_MAX_PORTS] = {in.data()}; srsran_chest_dl_estimate_cfg(&chest, &sf, &cfg, inp, &res);
      raw += res.rsrp; noi += res.noise_estimate; cnt++;
    }
    raw /= cnt; noi /= cnt;
    double href = sig_ref * (multipath ? 1.25 : 1.0);
    double s2 = sig_ref / pow(10.0, snr_db / 10.0);
    printf("%6.0f   %7.2f   %7.3f   %7.2f   \n", snr_db, 10 * log10(raw / href), noi / s2,
           (raw - 1.25 * noi) > 0 ? 10 * log10((raw - 1.25 * noi) / href) : -99.0);
  }
  return 0;
}
