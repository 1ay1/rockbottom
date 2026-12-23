#pragma once
// brand.hpp — the rockbottom logo, once, for both front ends.
//
// The wordmark is block-element art: the terminal prints it, the window decodes the
// same strings into pixels, so the two can't drift apart.

#include <array>
#include <cstddef>
#include <string_view>
#include <vector>

namespace rockbottom::brand {

/// "ROCKBOTTOM", three rows of half blocks.
inline constexpr std::array<std::string_view, 3> kWordmark = {
    "█▀▄ █▀█ █▀▀ █ █ █▀▄ █▀█ ▀█▀ ▀█▀ █▀█ █▀▄▀█",
    "█▀▄ █ █ █   █▀▄ █▀▄ █ █  █   █  █ █ █ █ █",
    "▀ ▀ ▀▀▀ ▀▀▀ ▀ ▀ ▀▀▀ ▀▀▀  ▀   ▀  ▀▀▀ ▀ ▀ ▀",
};
/// The mountain under it, falling to a flat line: the machine at rock bottom.
inline constexpr std::string_view kSlope = "▇▆▅▄▃▂▁▁▁▁▁▁▁▁▁▁▁▁";
inline constexpr std::string_view kPitch = "your computer is fine, buddy.";
/// The same, when it would be a lie: `level` is a Health, 0 calm to 3 critical.
[[nodiscard]] constexpr std::string_view pitch(int level) {
    return level <= 0 ? kPitch : level == 1 ? "your computer is busy, buddy. it's fine."
         : level == 2 ? "your computer is having a day, buddy." : "your computer is not fine, buddy.";
}

/// One character cell of the art.
struct Cell {
    int  eighths = 0;       // how much of it is filled, from the bottom
    bool upper = false;     // the upper half instead
};

/// Decodes spaces and U+2580..U+2588, which are all the art is made of.
[[nodiscard]] constexpr std::vector<Cell> cells(std::string_view s) {
    std::vector<Cell> out;
    for (std::size_t i = 0; i < s.size();) {
        if (s[i] == ' ' || i + 2 >= s.size()) { out.push_back({}); ++i; continue; }
        const int block = static_cast<unsigned char>(s[i + 2]) - 0x80;
        out.push_back(block == 0 ? Cell{4, true} : Cell{block, false});
        i += 3;
    }
    return out;
}

inline constexpr std::size_t kWordmarkCells = cells(kWordmark[0]).size();
static_assert(cells(kWordmark[1]).size() == kWordmarkCells && cells(kWordmark[2]).size() == kWordmarkCells);

}  // namespace rockbottom::brand
