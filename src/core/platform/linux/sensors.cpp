// platform/linux/sensors.cpp — hardware temperatures from /sys/class/hwmon.
//
// The canonical Linux sensor source (what `sensors` / lm-sensors reads). Each
// hwmon device exposes a "name" plus tempN_input (milli-°C), optional
// tempN_label / tempN_max / tempN_crit. We surface every readable temp, tagged
// with a coarse zone (cpu/nvme/drive/acpi/…) so the UI can group them. Idle
// cost is a handful of small sysfs reads; nothing spawns.

#include "../../sampler.hpp"
#include "../../smu_pm_table.hpp"
#include "procfs.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <dirent.h>
#include <sys/stat.h>
#include <fstream>
#include <string>

namespace rockbottom {

namespace {

using procfs::slurp;
using procfs::trim;

float read_milli_c(const std::string& path) {
    std::string v = trim(slurp(path));
    if (v.empty()) return 0;
    return static_cast<float>(std::strtod(v.c_str(), nullptr) / 1000.0);
}

// Coarse grouping from the hwmon device "name" so the UI can bucket sensors.
std::string zone_of(const std::string& name) {
    std::string n = name;
    for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (n.find("coretemp") != std::string::npos || n.find("k10temp") != std::string::npos ||
        n.find("zenpower") != std::string::npos || n.find("cpu") != std::string::npos)
        return "cpu";
    if (n.find("nvme") != std::string::npos)      return "nvme";
    if (n.find("drivetemp") != std::string::npos) return "drive";
    if (n.find("acpitz") != std::string::npos)    return "acpi";
    if (n.find("bat") != std::string::npos)       return "battery";
    if (n.find("pch") != std::string::npos || n.find("chipset") != std::string::npos)
        return "chipset";
    if (n.find("wifi") != std::string::npos || n.find("iwlwifi") != std::string::npos)
        return "wifi";
    return n.empty() ? "other" : n;
}

}  // namespace

void Sampler::sample_sensors(std::vector<Sensor>& out) {
    out.clear();
    // Which sensors there are, their names and their limits don't change from
    // one reading to the next, and finding them out is four files a sensor.
    // So that is done now and then (a drive or a dock can bring more), and a
    // reading is one read of each, from a file kept open.
    // The directory itself says when one came or went (its time of change),
    // so it is asked that, and they are listed anew when it differs; and every
    // ten minutes whatever it says.
    const auto now = std::chrono::steady_clock::now();
    struct ::stat dir{};
    const long long changed = ::stat("/sys/class/hwmon", &dir) == 0
        ? static_cast<long long>(dir.st_mtim.tv_sec) * 1000000000ll + dir.st_mtim.tv_nsec : -1;
    if (sensors_listed_at_.time_since_epoch().count() == 0 || changed != sensors_changed_ ||
        now - sensors_listed_at_ >= std::chrono::minutes(10)) {
        sensors_listed_at_ = now;
        sensors_changed_ = changed;
        list_sensors();
    }
    char reading[32];
    for (std::size_t i = 0; i < sensor_slots_.size(); ++i) {
        SensorSlot& slot = sensor_slots_[i];
        // A core's temperature is a register, read in microseconds. A drive's
        // is a command sent to the drive, a board's a call into ACPI: tens of
        // times the cost, and milliseconds in which the sample waits. Those
        // drift slowly, so one that took long twice is asked every third time.
        if (slot.slow < 2 || now - slot.read_at >= std::chrono::milliseconds(5500)) {
            const auto began = std::chrono::steady_clock::now();
            const bool ok = sensor_fds_.read(i, reading) > 0;
            const auto took = std::chrono::steady_clock::now() - began;
            slot.read_at = now;
            slot.slow = took > std::chrono::microseconds(60) ? std::min(slot.slow + 1, 2) : 0;
            slot.last_c = ok ? static_cast<float>(std::strtod(reading, nullptr) / 1000.0) : 0;
        }
        const float t = slot.last_c;
        if (t <= 0 || t > 200) continue;   // unreadable, or implausible
        Sensor s;
        s.label  = slot.label;
        s.zone   = slot.zone;
        s.temp_c = t;
        s.high_c = slot.high_c;
        s.crit_c = slot.crit_c;
        out.push_back(std::move(s));
    }
    add_core_temps(out);
}

void Sampler::list_sensors() {
    sensor_slots_.clear();
    sensor_fds_.reset();
    DIR* d = ::opendir("/sys/class/hwmon");
    if (!d) return;

    dirent* e;
    while ((e = ::readdir(d)) != nullptr) {
        if (e->d_name[0] == '.') continue;
        std::string base = std::string("/sys/class/hwmon/") + e->d_name;
        std::string dev_name = trim(slurp(base + "/name"));
        std::string zone = zone_of(dev_name);

        // tempN_input, N = 1.. — but STOP at the first run of misses rather
        // than probing a fixed 1..32. hwmon numbers its inputs contiguously
        // from 1. A short miss tolerance keeps us safe against the rare driver
        // that leaves a gap.
        int misses = 0;
        for (int i = 1; i <= 32 && misses < 4; ++i) {
            std::string stem = base + "/temp" + std::to_string(i);
            if (read_milli_c(stem + "_input") <= 0) { ++misses; continue; }   // absent OR unreadable
            misses = 0;

            std::string label = trim(slurp(stem + "_label"));
            if (label.empty()) {   // a board's are often all nameless: number them, so each can be told from the next
                label = dev_name.empty() ? ("temp" + std::to_string(i)) : dev_name;
                if (i > 1 && !dev_name.empty() && zone != "cpu") label += " " + std::to_string(i);
            }

            // hwmon labels and device names are driver-supplied sysfs strings
            // that reach the sensors pane; sanitize at the data boundary like
            // every other displayed string.
            sensor_slots_.push_back({procfs::sanitize_display(label), zone, read_milli_c(stem + "_max"), read_milli_c(stem + "_crit")});
            sensor_fds_.open(stem + "_input");
        }
    }
    ::closedir(d);
}

void Sampler::add_core_temps(std::vector<Sensor>& out) {
    std::vector<Sensor> cores;
    switch (core_temp_src_) {
    case CoreTempSource::Unprobed:
        // The mailbox first: it is the only source with per-core figures on
        // Strix Halo, whose gpu_metrics leaves temperature_core[] at 0.
        cores = smu::strix_halo_core_temps(slurp(smu::kStrixHaloPmTablePath));
        core_temp_src_ = cores.empty() ? CoreTempSource::None : CoreTempSource::StrixHaloSmu;
        if (cores.empty() && apu_now_ && !apu_now_->core_temps.empty()) {
            cores = apu_now_->core_temps;
            core_temp_src_ = CoreTempSource::GpuMetrics;
        }
        break;
    case CoreTempSource::StrixHaloSmu:
        cores = smu::strix_halo_core_temps(slurp(smu::kStrixHaloPmTablePath));
        break;
    case CoreTempSource::GpuMetrics:
        if (apu_now_) cores = apu_now_->core_temps;
        break;
    case CoreTempSource::None:
        break;
    }
    for (Sensor& s : cores) out.push_back(std::move(s));

    // Group by zone, hottest first within a zone, so the UI reads top-down.
    std::stable_sort(out.begin(), out.end(), [](const Sensor& a, const Sensor& b) {
        if (a.zone != b.zone) return a.zone < b.zone;
        return a.temp_c > b.temp_c;
    });
}

}  // namespace rockbottom
