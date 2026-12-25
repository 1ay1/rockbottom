#pragma once
// model/apps.hpp — processes added up into the programs a person knows, and
// the treemap that shows them. Pure; tests/core_logic_test.cpp pins both.

#include "../core/metrics.hpp"
#include "app_group.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rockbottom::model {

struct AppUse {
    std::string   key;          // identity: a bundle path, or the process name
    std::string   name;
    double        cpu = 0;      // % of one core
    std::uint64_t mem = 0;      // bytes
    int           procs = 0;
    int           pid = 0;      // its heaviest process, for "show me"
};

// The .app a command line starts in. An .app that only appears as an argument
// ("open /Applications/X.app/") doesn't count: its path starts after a space.
inline std::string_view bundle_of_command(std::string_view cmd) {
    if (!cmd.starts_with('/')) return {};
    const std::string_view b = tray::app_bundle_of(cmd);
    return b.find(" /") == std::string_view::npos ? b : std::string_view{};
}

// Which program each process belongs to. On macOS a bundle says so. Elsewhere a
// helper is started by its program from the very same executable, whatever it
// then calls itself: Firefox's "Isolated Web Co" and "WebExtensions" both run
// /usr/lib/firefox/firefox, as does the firefox that is their parent.
class Programs {
public:
    explicit Programs(const std::vector<ProcInfo>& procs) {
        by_pid_.reserve(procs.size());
        for (const ProcInfo& p : procs) by_pid_.emplace(p.pid, &p);
    }
    /// Its identity: a bundle path, or the name of the process that started it all.
    std::string key_of(const ProcInfo& p) const {
        if (const auto bundle = bundle_of_command(p.cmd); !bundle.empty()) return std::string(bundle);
        const std::string_view exe = executable(p);
        const ProcInfo* top = &p;
        for (int up = 0; !exe.empty() && up < 32; ++up) {
            const auto it = by_pid_.find(top->ppid);
            if (it == by_pid_.end() || it->second == top || executable(*it->second) != exe) break;
            top = it->second;
        }
        return top->name;
    }
    static std::string name_of(std::string_view key) { return key.starts_with('/') ? std::string(tray::display_name_of(key)) : std::string(key); }

private:
    /// The path a command line starts with. Not a shell's: a script that runs
    /// another is not one program with it.
    static std::string_view executable(const ProcInfo& p) {
        std::string_view exe = p.cmd;
        if (!exe.starts_with('/')) return {};
        exe = exe.substr(0, exe.find(' '));
        const std::string_view name = exe.substr(exe.rfind('/') + 1);
        for (const std::string_view shell : {"sh", "bash", "dash", "zsh", "fish", "ksh", "busybox"}) if (name == shell) return {};
        return exe;
    }
    std::unordered_map<int, const ProcInfo*> by_pid_;
};

inline std::vector<AppUse> group_apps(const std::vector<ProcInfo>& procs) {
    struct Best { std::size_t at; double score; };
    const Programs programs(procs);
    std::vector<AppUse> out;
    std::unordered_map<std::string, Best> index;
    for (const ProcInfo& p : procs) {
        if (p.pid == 0) continue;
        std::string key = programs.key_of(p);
        const std::uint64_t mem = p.footprint.value ? p.footprint.value : p.rss.value;
        const double score = p.cpu + static_cast<double>(mem) / 1e9;
        auto [it, fresh] = index.try_emplace(std::move(key), Best{out.size(), -1.0});
        if (fresh) {
            AppUse a;
            a.key = it->first;
            a.name = Programs::name_of(a.key);
            out.push_back(std::move(a));
        }
        AppUse& a = out[it->second.at];
        a.cpu += p.cpu;
        a.mem += mem;
        ++a.procs;
        if (score > it->second.score) { it->second.score = score; a.pid = p.pid; }
    }
    return out;
}

// Every process of the app `p` is part of, by pid; empty when it isn't part of
// one, or its processes all go by one name and that says it. The same rule
// group_apps adds them up by.
inline std::vector<int> pids_of_app(const std::vector<ProcInfo>& procs, const ProcInfo& p) {
    std::vector<int> out;
    const Programs programs(procs);
    const std::string key = programs.key_of(p);
    bool one_name = !key.starts_with('/');
    for (const ProcInfo& q : procs) {
        if (q.pid <= 1 || programs.key_of(q) != key) continue;
        out.push_back(q.pid);
        one_name = one_name && q.name == p.name;
    }
    if (one_name) return {};
    std::sort(out.begin(), out.end());
    return out;
}

// The file a command is about, where it names one: what a compiler compiles or
// an interpreter runs. It tells eighteen processes called cc1plus apart.
inline std::string_view subject_of(std::string_view cmd) {
    for (std::size_t at = cmd.find(' '); at < cmd.size();) {
        const std::size_t from = cmd.find_first_not_of(' ', at);
        if (from == std::string_view::npos) break;
        at = std::min(cmd.find(' ', from), cmd.size());
        std::string_view word = cmd.substr(from, at - from);
        if (word.starts_with('-')) continue;
        word.remove_prefix(word.rfind('/') + 1);   // npos + 1 is 0
        const std::size_t dot = word.rfind('.');
        if (dot == std::string_view::npos || dot == 0) continue;
        for (const std::string_view ext : {"c", "cc", "cpp", "cxx", "m", "mm", "s", "S", "rs", "go", "zig", "swift", "java", "kt", "hs", "py", "js", "mjs", "cjs", "ts", "rb", "pl", "php", "lua", "sh", "jar", "tex"})
            if (word.substr(dot + 1) == ext) return word;
    }
    return {};
}

// Whether its command says more than its name does. A kernel thread's is its
// name in brackets.
inline bool tells_more(const ProcInfo& p) {
    return !p.cmd.empty() && p.cmd != p.name && !(p.cmd.size() == p.name.size() + 2 && p.cmd.front() == '[' && p.cmd.back() == ']' && p.cmd.find(p.name) == 1);
}

struct Tile { float x = 0, y = 0, w = 0, h = 0; };

// Squarified treemap (Bruls, Huizing, van Wijk): rectangles whose areas are
// proportional to `values`, as close to square as they come. `values` must be
// positive and sorted, biggest first; tile i belongs to value i.
inline std::vector<Tile> squarify(const std::vector<double>& values, float width, float height) {
    std::vector<Tile> out(values.size());
    double sum = 0;
    for (const double v : values) sum += v;
    if (sum <= 0 || width <= 0 || height <= 0) return out;
    const double scale = static_cast<double>(width) * static_cast<double>(height) / sum;

    double x = 0, y = 0, w = width, h = height;
    std::size_t i = 0;
    while (i < values.size()) {
        const double side = std::min(w, h);
        // Grow the row while its worst aspect ratio keeps improving.
        double row = 0, worst = 0;
        std::size_t end = i;
        while (end < values.size()) {
            const double next = row + values[end] * scale;
            const double big = values[i] * scale, small = values[end] * scale;
            const double ratio = small <= 0 ? 1e300
                : std::max(side * side * big / (next * next), next * next / (side * side * small));
            if (end > i && ratio > worst) break;
            row = next;
            worst = ratio;
            ++end;
        }
        const double thick = side > 0 ? row / side : 0;
        double along = 0;
        for (std::size_t k = i; k < end; ++k) {
            const double len = thick > 0 ? values[k] * scale / thick : 0;
            out[k] = w >= h ? Tile{static_cast<float>(x), static_cast<float>(y + along), static_cast<float>(thick), static_cast<float>(len)}
                            : Tile{static_cast<float>(x + along), static_cast<float>(y), static_cast<float>(len), static_cast<float>(thick)};
            along += len;
        }
        if (w >= h) { x += thick; w -= thick; }
        else        { y += thick; h -= thick; }
        i = end;
    }
    return out;
}

}  // namespace rockbottom::model
