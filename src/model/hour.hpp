// model/hour.hpp — the last hour, remembered well enough to answer "what just
// happened?": how busy the CPU was in each 15 s slot, and which apps did it.
//
// Pure bookkeeping over a caller-supplied clock, so it is tested everywhere.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rockbottom::tray {

class Hour {
public:
    static constexpr int    kSlots = 240;
    static constexpr double kSlotSec = 15;
    static constexpr int    kTop = 3;

    struct Load {                // one app, in one sample
        std::string_view key;    // its identity (a path)
        std::string_view name;
        double           cpu;    // % of one core
    };
    struct App {
        std::string name;
        float       cpu = 0;     // % of one core, averaged over the slot
    };
    struct Slot {
        std::int64_t           id = -1;
        float                  cpu = 0;   // 0..1, averaged over the slot
        int                    napps = 0;
        std::array<App, kTop>  apps;      // biggest first
    };

    // `now` is in seconds on a clock that keeps running through sleep. A sample
    // speaks for the time since the previous one, but never for a long gap: the
    // machine was asleep or nobody was looking. The first one only starts the
    // clock: per-app figures over the instant since launch are noise.
    void add(double now, double cpu, const std::vector<Load>& loads) {
        const double dt = last_ < 0 ? 0 : std::clamp(now - last_, 0.0, kMaxStep);
        last_ = now;
        const auto id = static_cast<std::int64_t>(now / kSlotSec);
        if (id != id_) {
            id_ = id;
            seconds_ = busy_ = 0;
            acc_.clear();
        }
        if (dt <= 0) return;
        seconds_ += dt;
        busy_ += cpu * dt;
        for (const Load& l : loads) {
            if (l.cpu < kFloor) continue;
            Acc& a = acc_[std::string(l.key)];
            if (a.name.empty()) a.name = l.name;
            a.cpu_sec += l.cpu * dt;
        }

        Slot& s = ring_[static_cast<std::size_t>(id % kSlots)];
        s.id = id;
        s.cpu = static_cast<float>(busy_ / seconds_);
        std::vector<const Acc*> top;
        top.reserve(acc_.size());
        for (const auto& [key, a] : acc_) top.push_back(&a);
        s.napps = static_cast<int>(std::min<std::size_t>(top.size(), kTop));
        std::partial_sort(top.begin(), top.begin() + s.napps, top.end(),
                          [](const Acc* a, const Acc* b) { return a->cpu_sec > b->cpu_sec; });
        for (int i = 0; i < s.napps; ++i) {
            const Acc& a = *top[static_cast<std::size_t>(i)];
            s.apps[static_cast<std::size_t>(i)] = App{a.name, static_cast<float>(a.cpu_sec / seconds_)};
        }
    }

    // Slot `i` of kSlots, oldest first, the last one being now. Null where
    // nothing was sampled: asleep, or not running yet.
    const Slot* at(int i) const {
        const std::int64_t id = id_ - (kSlots - 1 - i);
        if (id_ < 0 || id < 0) return nullptr;
        const Slot& s = ring_[static_cast<std::size_t>(id % kSlots)];
        return s.id == id ? &s : nullptr;
    }

private:
    static constexpr double kMaxStep = 6;    // slowest cadence (5 s) plus slack
    static constexpr double kFloor = 0.5;    // % of a core worth remembering

    struct Acc { std::string name; double cpu_sec = 0; };

    std::array<Slot, kSlots>             ring_;
    std::unordered_map<std::string, Acc> acc_;   // the current slot, per app
    std::int64_t                         id_ = -1;
    double                               last_ = -1, seconds_ = 0, busy_ = 0;
};

}  // namespace rockbottom::tray
