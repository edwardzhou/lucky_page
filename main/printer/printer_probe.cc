// printer_probe.cc —— 见 printer_probe.h
#include "printer/printer_probe.h"

namespace probe {

Probe Verdict(int got_bytes) {
    if (got_bytes <= 0) return Probe::kSilent;
    if (got_bytes > 4) return Probe::kNoise;
    return Probe::kPresent;
}

Probe Combine(Probe a, Probe b) {
    if (a == Probe::kPresent || b == Probe::kPresent) return Probe::kPresent;
    if (a == Probe::kNoise || b == Probe::kNoise) return Probe::kNoise;
    return Probe::kSilent;
}

}  // namespace probe
