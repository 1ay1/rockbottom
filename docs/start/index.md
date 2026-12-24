# Five minutes with rb

The handful of things that cover most days.

## Read the top line

Run `rb`, and `rb` again for the window. The line at the top is the answer to "is my computer okay?". Green is calm, blue is busy, orange is stressed, red is critical. When something is wrong it says what, and usually names the process. That is often all you need. [More about the verdict](https://1ay1.github.io/rockbottom/verdict/).

## Find something

Press `/` and type part of a name. It takes more than names:

| Type | To see |
|---|---|
| `firefox` | anything called that |
| `port:8080` | who is using port 8080 |
| `cpu:>20` | whatever uses more than 20% of a core |
| `mem:>1g` | whatever holds more than a gigabyte |
| `user:ana !ssh` | everything of ana's except ssh |

`Esc` clears it. [All of the filter language](https://1ay1.github.io/rockbottom/processes/#filter).

## End something

Choose it with `↑` `↓` and press `x`. rb asks first. If the process ignores that, `K` ends it by force.

## Look closer

A number opens a subject: in the terminal `1` is CPU, `2` memory, `3` network, `4` GPU, `5` disk. `Enter` opens the process you're on. `Esc` goes back.

## See who started what

`t` turns the list into a tree and back, so the six compilers that appeared from nowhere lead back to the build that started them.

## Make it yours

`T` opens [the themes](https://1ay1.github.io/rockbottom/themes/) beside the live screen; type, look, `Enter` keeps one. `?` lists every key.
