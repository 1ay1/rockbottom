---
title: Themes and fonts
nav: Themes and fonts
group: using it
desc: Hundreds of colour schemes, judged on your own screen's numbers instead of a sample.
---
## Themes

[[T]], in the window and in the terminal. The list opens beside the live screen: type to search, arrows to try, [[Enter]] keeps, [[Esc]] goes back to what you had.

{shot:term-themes|The theme picker docked beside the live terminal screen|in the terminal}

They are the ones people already use: Catppuccin, Gruvbox, Nord, Tokyo Night, Dracula, Solarized, Everforest, and the iTerm and Windows Terminal collections. The terminal version has 616, one of which, `native`, uses your terminal's own colours. The window has 635: 615 of the same, and twenty made for it, among them Northern Lights, Neon, Dusk, translucent Glass, Brutal and true-black Black.

{shot:window-gallery|The theme drawer open beside the window|in the window}

**Match the system** in the window follows your desktop's light and dark.

```sh
rb --theme=tokyonight    # for this run; spelling is forgiving
rb --themes              # list them all
```

Tip: This site wears them too. Press [[t]].

## Fonts

[[F]] in the window lists every font family you have installed, each in its own letters. Numbers can have a font of their own, and the text size is set there as well. `rb --font=Inter` starts with one.

{shot:window-fonts|The font drawer, each family in its own letters|fonts}

In the terminal, the font is your terminal's.
