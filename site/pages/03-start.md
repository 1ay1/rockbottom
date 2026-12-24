---
title: Five minutes with rb
nav: Five minutes
group: getting started
desc: The handful of things that cover most days.
---
## Read the top line

Run `rb`, and `rb` again for the window. The line at the top is the answer to "is my computer okay?". Green is calm, blue is busy, orange is stressed, red is critical. When something is wrong it says what, and usually names the process. That is often all you need. [More about the verdict](/verdict/).

## Find something

Press [[/]] and type part of a name. It takes more than names:

| Type | To see |
|---|---|
| `firefox` | anything called that |
| `port:8080` | who is using port 8080 |
| `cpu:>20` | whatever uses more than 20% of a core |
| `mem:>1g` | whatever holds more than a gigabyte |
| `user:ana !ssh` | everything of ana's except ssh |

[[Esc]] clears it. [All of the filter language](/processes/#filter).

## End something

Choose it with [[↑]] [[↓]] and press [[x]]. rb asks first. If the process ignores that, [[K]] ends it by force.

## Look closer

A number opens a subject: in the terminal [[1]] is CPU, [[2]] memory, [[3]] network, [[4]] GPU, [[5]] disk. [[Enter]] opens the process you're on. [[Esc]] goes back.

## See who started what

[[t]] turns the list into a tree and back, so the six compilers that appeared from nowhere lead back to the build that started them.

{shot:window-tree|The process tree: thick bright lines lead from cargo to the rustc processes that are using the CPU|the tree in the window: follow the brightest line to whatever is busy}

## Make it yours

[[T]] opens [the themes](/themes/) beside the live screen; type, look, [[Enter]] keeps one. [[?]] lists every key.
