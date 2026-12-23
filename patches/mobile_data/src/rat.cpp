// SPDX-License-Identifier: Apache-2.0
// aera-rat: tiny recovery helper that reads/sets the modem's RAT mode mask over QMI NAS.
// Needs the modem already up (aera-cellular-provider started MSS) and qrtr-ns running.
//
//   aera-rat get                    print current mode-preference mask
//   aera-rat set lte|nr-lte|auto    presets (4G only / 5G+4G / everything)
//   aera-rat set 0x50               raw bitmask
//   options: --sub 1|2   bind NAS to that SIM first (DSDS)
//            --permanent ask the modem to keep it (default: power-cycle only)
#include "qmi.hpp"
#include <cstdio>
#include <cstdlib>
#include <memory>
using namespace aera::mobile;

// QMI NAS mode-preference bits (public QMI NAS spec, as used by libqmi).
// Verify with `get` on your device before trusting `set`.
static const struct { uint16_t bit; const char *name; } kBits[] = {
  {0x01,"CDMA1x"},{0x02,"EVDO"},{0x04,"GSM"},{0x08,"UMTS"},{0x10,"LTE"},{0x20,"TDSCDMA"},{0x40,"NR5G"}};

static std::string Describe(uint16_t m) {
  std::string s; for (auto &b : kBits) if (m & b.bit) { if (!s.empty()) s += "+"; s += b.name; }
  return s.empty() ? "none" : s;
}
static bool ParseMask(const std::string &a, uint16_t *out) {
  if (a == "lte") *out = 0x10;                 // 4G only
  else if (a == "nr-lte") *out = 0x50;         // 5G + 4G (NSA needs the LTE anchor)
  else if (a == "auto") *out = 0x5C;           // GSM+UMTS+LTE+NR5G
  else { char *e = nullptr; unsigned long v = strtoul(a.c_str(), &e, 0);
         if (!e || *e || !v || v > 0x7F) return false;
         *out = (uint16_t)v; }
  return true;
}
static bool ReadMask(QmiClient &nas, uint16_t *mask) {
  const Values v = nas.Call(0x34, {}, 5);               // Get System Selection Preference
  const Bytes &f = Field(v, 0x11);                      // TLV 0x11 = mode preference
  if (f.size() != 2) return false;
  *mask = U16(f.data()); return true;
}

int main(int argc, char **argv) {
  std::string cmd, arg; int sub = 0; bool permanent = false;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--sub" && i + 1 < argc) sub = atoi(argv[++i]);
    else if (a == "--permanent") permanent = true;
    else if (cmd.empty()) cmd = a; else arg = a;
  }
  if (cmd != "get" && !(cmd == "set" && !arg.empty())) {
    fprintf(stderr, "usage: aera-rat get | set lte|nr-lte|auto|0xMASK [--sub 1|2] [--permanent]\n"); return 2;
  }
  try {
    std::vector<Endpoint> eps = Discover();
    Endpoint nase{}; bool ok = false;
    for (auto &e : eps) if (e.service == 3) { nase = e; ok = true; break; }
    if (!ok) { fprintf(stderr, "NAS service not found (is the modem up?)\n"); return 1; }
    QmiClient nas(nase);
    if (sub == 1 || sub == 2) { Bytes b; Tlv(b, 1, {(uint8_t)(sub - 1)}); nas.Call(0x45, b, 6); }

    uint16_t cur = 0;
    if (ReadMask(nas, &cur)) printf("current: 0x%02x (%s)\n", cur, Describe(cur).c_str());
    else printf("current: unavailable\n");
    if (cmd == "get") return 0;

    uint16_t want = 0;
    if (!ParseMask(arg, &want)) { fprintf(stderr, "bad mask '%s'\n", arg.c_str()); return 2; }
    Bytes req;
    Bytes m; Put16(m, want);  Tlv(req, 0x11, m);                       // mode preference
    Tlv(req, 0x17, {(uint8_t)(permanent ? 1 : 0)});                   // change duration: 0=power cycle, 1=permanent
    nas.Call(0x33, req, 10);                                          // Set System Selection Preference
    uint16_t now = 0;
    if (ReadMask(nas, &now)) printf("now:     0x%02x (%s)\n", now, Describe(now).c_str());
    return 0;
  } catch (const std::exception &e) { fprintf(stderr, "error: %s\n", e.what()); return 1; }
}
