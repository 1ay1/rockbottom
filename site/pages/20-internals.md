---
title: How it works
nav: How it works
group: reference
desc: One core that knows nothing of any system, a small part for each, and two ways to draw it.
---
## The parts

| Part | Where | |
|---|---|---|
| Units | `src/core/units.hpp` | bytes, hertz and ratios as types of their own |
| Sampler | `src/core/sampler.cpp` | asks for the readings, each at its own pace |
| Platform | `src/core/platform/` | one directory each for Linux, macOS and Windows |
| Verdict | `src/core/verdict.cpp` | turns readings into findings, and picks the headline |
| Model | `src/model/` | filtering, ordering, apps, the last hour: shared by both faces |
| Terminal | `src/tui/` | drawn by [maya](https://github.com/1ay1/maya) |
| Window | `src/gui/` | drawn by [mayag](https://github.com/1ay1/mayag): Metal, Direct3D 11 or Vulkan |
| Tray | `src/tray/` | the icon on each system |

## A sample

A background thread fills in a `Snapshot`, a plain value with everything rb knows at that moment, and hands it over. The screen is a function of the last snapshot and of what you've pressed. Nothing drawn reaches back into the system, so a slow disk can't freeze the picture.

## The verdict

Each check that finds something adds a finding with a score, a headline and its evidence. The highest score becomes the verdict: from 70 it is critical, from 45 stressed, below that busy, and with no findings at all, calm. All of it is in `verdict.cpp`, and easy to argue with.

## Units that don't mix

Every quantity has a type that knows its unit, so adding bytes to hertz doesn't compile:

```cpp
using Bytes = Strong<BytesTag, std::uint64_t>;      // storage, memory
using Hertz = Strong<HertzTag, std::uint64_t>;      // clock speed
template <class Q> struct Rate { double per_sec; }; // Q, per second

// the one way from Bytes to Bytes per second
constexpr ByteRate rate(Bytes delta, double dt_sec) noexcept;
```

## Where the numbers come from

- **Linux**: `/proc` and `/sys`, netlink for sockets and Wi-Fi, `nvidia-smi` for NVIDIA.
- **macOS**: mach host statistics, `sysctl`, `libproc` and IOKit.
- **Windows**: `NtQuerySystemInformation` for all processes in one call, IP Helper for the network, DXGI and the performance counters for the GPU.

## Tested by

The core's logic, the terminal's drawing and the window's behaviour each have tests, and `rb --selfcheck` runs the real collectors on Linux, macOS and Windows for every change.
