---
title: Questions
nav: Questions
group: reference
desc: The ones people ask first.
---
## How is it different from htop or btop?

They show you the numbers. rb reads them and tells you what is going on in one sentence, and which process is behind it. It also shows the GPU, open ports, drive health and who is using a shared machine, and has a window as well as a terminal version.

## Can it replace nvtop?

For most people, yes. The GPU pane has load over time, video memory, temperature, power, clocks, fan, encode and decode, and the processes using the card, for NVIDIA, AMD and Intel.

## Can it replace Task Manager or Activity Monitor?

That is the idea. You can end, pause and reprioritise processes, see what uses the disk and network, and look back over the last hour.

## Does it send anything anywhere?

No. There is no telemetry, no account and no check for updates. The last hour is kept in memory only.

## Does it run on a server?

Yes. Over ssh `rb` is the terminal version, and the [users pane](/terminal/#7-users) is made for shared machines.

## Do I need to be root?

No. A few things about other people's processes and the health of drives need it; the rest doesn't.

## Is it safe to press the wrong key?

Ending a process always asks first. In a user's pane rb refuses to end everything of root's, and it never ends itself.

## Why does CPU go over 100%?

100% is one core. A program busy on three cores shows 300%.

## Does it need any libraries?

No. It is one file.

## Is it free?

Yes, and open source, under the MIT licence.
