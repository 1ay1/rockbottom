// model/drain.hpp — what has been using the battery since it was unplugged.
//
// Two measurements meet here: the watts leaving the battery, and the energy the
// kernel says each process's CPU work took. The apps never add up to the
// battery. What's left is the screen, the GPU, the radios and the system, and
// it is reported as exactly that rather than spread over the apps.
//
// Pure bookkeeping over a caller-supplied clock, so it is tested everywhere.
#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rockbottom::tray {

class Drain {
public:
    struct Use {                 // energy one app used since the last sample
        std::string_view key;    // its identity (a path)
        std::string_view name;
        double           joules;
    };
    struct Share {
        std::string name;
        double      part = 0;    // 0..1 of what left the battery
    };

    // `now` is in seconds on a clock that keeps running through sleep; `watts`
    // is what the battery is giving, positive. Unplugging starts over; plugging
    // in stops the count but keeps the answer.
    void add(double now, bool on_battery, double watts, const std::vector<Use>& uses) {
        const double dt = now - last_;
        last_ = now;
        if (!on_battery) { active_ = false; return; }
        if (!active_) {
            active_ = true;
            seconds_ = battery_ = 0;
            apps_.clear();
            return;   // the first sample spans time on mains
        }
        // Over a sleep the two sides stop matching: energy without a wattage.
        if (dt <= 0 || dt > kMaxStep || watts <= 0) return;
        seconds_ += dt;
        battery_ += watts * dt;
        for (const Use& u : uses) {
            if (u.joules <= 0) continue;
            App& a = apps_[std::string(u.key)];
            if (a.name.empty()) a.name = u.name;
            a.joules += u.joules;
        }
    }

    bool   active() const { return active_; }
    double seconds() const { return seconds_; }   // awake time on battery
    // Under a couple of minutes the battery gauge has barely updated.
    bool   ready() const { return seconds_ >= kSettle && !apps_.empty(); }

    // The `n` biggest apps, largest first, leaving out anything under 1%.
    std::vector<Share> top(std::size_t n) const {
        double sum = 0;
        std::vector<const App*> order;
        order.reserve(apps_.size());
        for (const auto& [key, a] : apps_) { order.push_back(&a); sum += a.joules; }
        const double whole = std::max(battery_, sum);   // the gauge lags bursts
        n = std::min(n, order.size());
        std::partial_sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(n), order.end(),
                          [](const App* a, const App* b) { return a->joules > b->joules; });
        std::vector<Share> out;
        for (std::size_t i = 0; i < n && whole > 0 && order[i]->joules / whole >= 0.01; ++i)
            out.push_back({order[i]->name, order[i]->joules / whole});
        return out;
    }

private:
    static constexpr double kMaxStep = 15;    // slowest cadence is 10 s
    static constexpr double kSettle = 120;

    struct App { std::string name; double joules = 0; };

    std::unordered_map<std::string, App> apps_;
    bool   active_ = false;
    double last_ = 0, seconds_ = 0, battery_ = 0;
};

}  // namespace rockbottom::tray
