---
title: On Windows
nav: Windows
group: your system
desc: The same program, in Windows' words, with an icon in the notification area.
---
## It speaks Windows

| Elsewhere | On Windows rb says |
|---|---|
| swap | page file |
| open files | handles |
| nice value | priority class: Idle, Below normal, Normal, Above normal, High |
| root | SYSTEM |
| stopped | suspended |

## Ending things

[[x]] **closes** a program's windows, which lets it ask about unsaved work. [[K]] is **End task**. [[l]] offers both, and suspend and resume. A process Windows marks as critical is never ended.

## The icon

Running `rb` puts a live icon in the notification area, and it stays after you close rb. Point, click, right-click: [what each does](/tray/#windows).

Next: In 0.8.0 `rb` opens the terminal version. From the next release it starts the icon, `rb` again opens the window, and `rb --tui` or **Open in a terminal** in the icon's menu is the terminal version.

## Without administrator rights

Everything above works. Temperatures, the clock of each core, SSD health and Wi-Fi signal need data Windows only gives to drivers or administrators, so those are left out. `rb --doctor` lists them.
