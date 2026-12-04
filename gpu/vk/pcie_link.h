// (longshot) The PCIe link between the CPU and a discrete GPU, as the start sees it (vk_pcie_link.cpp pcie_link_probe): the
// GB/s a short probe measures each way once the device is made, the link the OS says was negotiated (Linux: sysfs, from the
// GPU up to its root port; Windows: the PCI bus driver's link properties, the same way up), and whether the link counts as
// slow. One "vk: pcie link:" line says all of it. The mirrors (vk_memory.cpp mirror_sync) bring the pages the CPU wrote to
// VRAM every submission, and the write-backs bring the GPU's back: on a card behind a narrow link (a laptop's x8, a x4 slot,
// an eGPU) that traffic costs a lot more than on a x16 one, so what is done about it must follow the link. The idea of a
// measured probe and of a slow-link mode is HeyListen's (Sacrappy, GPL-3; RX_VK_SLOW_LINK_GBPS=9 there); the code is
// Longshot's own. Nothing reads DevicePolicy::slow_link yet: this says what the link is, so a log shows it.
// Plain code with no Vulkan calls: tests/test_pcie_link.py runs it.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace mkwvk {

/// Once, after the device is made (create_device): on a discrete GPU, the probe and the OS's link, logged, and
/// dev.policy.slow_link set by pcie_link::slow. pci_bus_info: the device has VK_EXT_pci_bus_info (its PCI address)
void pcie_link_probe(bool pci_bus_info);

namespace pcie_link {

constexpr double kSlowGbps = 9;   // (RX_VK_SLOW_LINK_GBPS unset: under PCIe 3.0 x16's or 4.0 x8's ~13 measured, over 3.0 x8's ~6.5)

/// A link's speed in GT/s from Linux's current_link_speed or max_link_speed ("16.0 GT/s PCIe", "8 GT/s", "2.5 GT/s PCIe");
/// 0 for anything else ("Unknown", empty)
inline double parse_gts(const char* s) {
    if (!s) return 0;
    char* end = nullptr;
    const double v = strtod(s, &end);
    if (end == s || !(v > 0)) return 0;
    while (*end == ' ') end++;
    return strncmp(end, "GT/s", 4) == 0 ? v : 0;
}
/// Windows' DEVPKEY_PciDevice_CurrentLinkSpeed and MaxLinkSpeed: the Link Status register's code, 1 (2.5 GT/s) to 6 (64 GT/s);
/// 0 for any other
inline double code_gts(uint32_t code) {
    static const double gts[] = {0, 2.5, 5, 8, 16, 32, 64};
    return code < sizeof gts / sizeof gts[0] ? gts[code] : 0;
}
/// What a link carries each way, in GB/s, its line code taken off (8b/10b up to 5 GT/s, 128b/130b from 8, FLIT's 242/256 at
/// 64) and nothing else: a measured copy gets 75 to 90 % of it. 0 when either is not known
inline double link_gbps(double gts, unsigned width) {
    if (!(gts > 0) || !width) return 0;
    const double code = gts <= 5 ? 0.8 : gts < 64 ? 128.0 / 130.0 : 242.0 / 256.0;
    return gts * width * code / 8;
}
/// A directory name that is a PCI address as sysfs writes it ("0000:01:00.0"): the hops from a GPU to its root port
inline bool pci_address(const char* s) {
    if (!s || strlen(s) != 12 || s[4] != ':' || s[7] != ':' || s[10] != '.') return false;
    for (int i = 0; i < 12; i++)
        if (i != 4 && i != 7 && i != 10 && !((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f') || (s[i] >= 'A' && s[i] <= 'F')))
            return false;
    return true;
}

/// One end of a link: its speed and width, and where it is (a PCI address, or "the GPU", "1 up"... where the OS gives none)
struct Hop {
    double gts = 0;
    unsigned width = 0;
    char where[24] = "";
    double gbps() const { return link_gbps(gts, width); }
};
/// The link as the OS has it: the narrowest of the hops from the GPU up, now and at most (now can be lower: a GPU at rest
/// drops its link's speed, NVIDIA's to 2.5 GT/s, until it has work), and the GPU's own. hops 0: nothing read, why says why
struct Negotiated {
    Hop now, most, own_now, own_most;
    int hops = 0;
    const char* why = "";
    /// A hop's speeds and widths (now, at most) from the GPU up: own the first one's, and the narrowest of each kept, the
    /// first of equals (the one nearest the GPU). A hop with neither known is not counted
    void add(double gts_now, unsigned width_now, double gts_most, unsigned width_most, const char* where) {
        if (!(link_gbps(gts_now, width_now) > 0) && !(link_gbps(gts_most, width_most) > 0)) return;
        const auto keep = [&](Hop& h, double gts, unsigned width) {
            const double g = link_gbps(gts, width);
            if (g > 0 && (!(h.gbps() > 0) || g < h.gbps())) {
                h.gts = gts, h.width = width;
                snprintf(h.where, sizeof h.where, "%s", where);
            }
        };
        if (!hops++) {
            keep(own_now, gts_now, width_now);
            keep(own_most, gts_most, width_most);
        }
        keep(now, gts_now, width_now);
        keep(most, gts_most, width_most);
    }
};

/// RX_VK_SLOW_LINK_GBPS: the GB/s under which the link is slow; unset or no number from 0 up: kSlowGbps
inline double threshold(const char* env) {
    if (!env || !*env) return kSlowGbps;
    char* end = nullptr;
    const double v = strtod(env, &end);
    while (end && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) end++;
    return end != env && end && !*end && v >= 0 && v < 1e6 ? v : kSlowGbps;
}
/// How RX_VK_SLOW_LINK forces it: -1 not (unset or empty: the measure decides), 0 fast ("0", "off", "false", "no", any case),
/// 1 slow (any other value)
inline int forced(const char* env) {
    if (!env) return -1;
    while (*env == ' ' || *env == '\t') env++;
    if (!*env) return -1;
    static const char* const off[] = {"0", "false", "off", "no"};
    for (const char* w : off) {
        size_t k = 0;
        while (w[k] && (env[k] | 0x20) == w[k]) k++;
        if (!w[k]) {
            const char* rest = env + k;
            while (*rest == ' ' || *rest == '\t' || *rest == '\r' || *rest == '\n') rest++;
            if (!*rest) return 0;
        }
    }
    return 1;
}
/// Whether the link counts as slow: as forced, else the host-to-device GB/s measured (the way the mirrors' syncs go) under
/// the threshold. Nothing measured (an integrated GPU, a probe that failed): not slow
inline bool slow(double up_gbps, double threshold_gbps, int forced_value) {
    if (forced_value >= 0) return forced_value == 1;
    return up_gbps > 0 && up_gbps < threshold_gbps;
}

} // namespace pcie_link
} // namespace mkwvk
