// Self-test of nr_sib1.h on a capture with a known SIB1 (srsRAN test vector, see README decision 64).
// ./nr_sib1_selftest -i FILE.dat -r 15.36e6 -c CENTRE_HZ -s SSB_SC0_HZ -p PCI -C CORESET0_IDX -k KSSB [-S SS0] [-n SLOT]
#include <cstdio>
#include <cstdlib>
#include <getopt.h>
#include <vector>

#include "nr_sib1.h"

int main(int argc, char** argv)
{
  nr_sib1::In in;
  const char* file = nullptr;
  in.scs_ssb_khz = 15;
  in.scs_c_khz   = 15;
  in.force_slot  = 0;
  in.verbose     = true;
  int o;
  while ((o = getopt(argc, argv, "i:r:c:s:p:C:k:S:n:u:t:3")) != -1) {
    switch (o) {
      case 'i': file = optarg; break;
      case 'r': in.fs = atof(optarg); break;
      case 'c': in.centre_hz = atof(optarg); break;
      case 's': in.ssb_sc0_hz = atof(optarg); break;
      case 'p': in.pci = atoi(optarg); break;
      case 'C': in.cs0_idx = atoi(optarg); break;
      case 'k': in.k_ssb = atoi(optarg); break;
      case 'S': in.ss0_idx = atoi(optarg); break;
      case 'n': in.force_slot = atoi(optarg); break;
      case 'u': in.force_k_unit_hz = atof(optarg); break;
      case 't': in.scs_c_khz = in.scs_ssb_khz = atoi(optarg); break;
      case '3': in.typeA_pos3 = true; break;
      default: return 1;
    }
  }
  if (!file) {
    fprintf(stderr, "usage: -i file -r srate -c centre -s ssb_sc0 -p pci -C cs0 -k kssb [-n slot]\n");
    return 1;
  }
  FILE* f = fopen(file, "rb");
  if (!f) return 1;
  std::vector<cf_t> x;
  cf_t              buf[4096];
  size_t            r;
  while ((r = fread(buf, sizeof(cf_t), 4096, f)) > 0) x.insert(x.end(), buf, buf + r);
  fclose(f);
  in.x = x.data();
  in.n = x.size();
  nr_sib1::Out out;
  nr_sib1::Decoder d(in);
  bool ok = d.run(out);
  printf("ok=%d why=%s tries=%u geometry=%s\n", ok, out.why.c_str(), out.tries, out.geometry.c_str());
  if (ok) {
    printf("mcc=%s mnc=%s tac=%ld nci=%ld\n%s\n", out.mcc.c_str(), out.mnc.c_str(), (long)out.tac, (long)out.nci,
           out.json.c_str());
  }
  return ok ? 0 : 2;
}
