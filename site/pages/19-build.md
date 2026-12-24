---
title: Building from source
nav: Building
group: reference
desc: Five commands, a recent compiler, and nothing else to install.
---
You need CMake 3.28 or newer and a C++26 compiler: GCC 16, Clang 22, or MSVC from a current Visual Studio 2022. The libraries come along as submodules.

## Linux

```sh
git clone --recurse-submodules https://github.com/1ay1/rockbottom
cd rockbottom
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/rb
```

That has the window, the terminal version and the tray icon. To keep it, copy `build/rb` to `~/.local/bin`, and run `rb --install-app` for the applications menu.

`-DRB_GUI=OFF` builds a fully static binary without the window, which runs on any Linux of that processor.

## macOS

With Homebrew's GCC, on Apple silicon or Intel:

```sh
brew install gcc cmake
git clone --recurse-submodules https://github.com/1ay1/rockbottom
cd rockbottom
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/rb
```

Apple's own compiler won't do yet: its library lacks something rb's needs. CMake finds the newest `g++` of Homebrew's by itself.

## Windows

In a *Developer PowerShell for VS*:

```powershell
git clone --recurse-submodules https://github.com/1ay1/rockbottom
cd rockbottom
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=cl
cmake --build build -j
.\build\rb.exe
```

## When it doesn't build

- **A submodule is missing**: `git submodule update --init --recursive`.
- **"rockbottom needs C++26"**: the compiler is too old. Name a newer one with `-DCMAKE_CXX_COMPILER=g++-16`.

## This website

The pages are Markdown in `site/pages`; `site/build.py` turns them into `docs/`. Each page here has an **edit** link.
