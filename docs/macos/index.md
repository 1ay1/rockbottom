# On a Mac

A window, a live Dock icon and a menu-bar item. Close the window and only the small one is left.

Next: The window, the Dock icon and the menu-bar item come with the next release. 0.8.0 is the terminal version.

## The window

- `rb` puts Rockbottom in the menu bar; `rb` again opens the window. Close it, with `⌘W` or `⌘Q`, and only the menu-bar item stays; the window's process ends and costs nothing. **Quit Rockbottom** in the item's menu ends both.
- `rb --install-app`, or **Add to Applications** in the Rockbottom menu, makes Rockbottom.app, so it is in Spotlight and the Dock.
- **The Dock icon is live**: its bars are the last seconds of CPU. **Live Dock Icon** in the menu turns that off.
- Double-click the top to fill the screen. It follows your own setting for title bars.
- **Open in Terminal** in the File menu starts the terminal version, in the terminal you last ran `rb` from.

## The menu bar

Dials, the last hour, top apps, and what used your battery. [All about it](https://1ay1.github.io/rockbottom/tray/#macos).

## Performance and efficiency cores

Cores are grouped by kind. If the efficiency cores are full while the fast ones aren't, the verdict says so.

## What macOS doesn't tell

Pressure as Linux measures it, time spent waiting for the disk, and the clock of each core have no macOS equivalent, so rb leaves them out.

## Intel Macs

There is no prebuilt binary, but [building it](https://1ay1.github.io/rockbottom/build/#macos) works.
