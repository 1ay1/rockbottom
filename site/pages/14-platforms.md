---
title: What each system can tell
nav: Platforms
group: your system
desc: rb shows what the system reports and leaves the rest out, instead of filling it with N/A.
---
| | Linux | macOS | Windows |
|---|---|---|---|
| CPU, every core | yes | yes | yes |
| clock of each core | yes | no | no |
| kinds of core (P/E, big.LITTLE) | yes | yes | yes |
| load average | yes | yes | worked out by rb |
| memory and swap | yes | yes | yes, page file |
| pressure (PSI) | yes | no | no |
| time waiting for the disk | yes | no | no |
| disk use of each process | yes | yes | yes |
| ports and connections | yes | yes | yes |
| GPU | yes | yes | yes |
| temperatures | yes | yes | no |
| thermal throttling | yes | no | no |
| Wi-Fi name and signal | yes | no | no |
| battery | yes | yes | yes |
| energy used by each app | no | Apple silicon | no |
| users and logins | yes | yes | yes |

`rb --doctor` says what works on yours, and why the rest doesn't.

## Graphics cards

NVIDIA, through `nvidia-smi`; AMD and Intel; Apple; and Mali and Adreno on phones and small boards. On Windows, anything with a WDDM driver. How much a card reports varies.

## Kinds of core

On processors with fast and slow cores, rb labels and groups them. `rb --topology` prints what it found:

```text
model     Apple M1
logical   8
clusters  heterogeneous — 4 Performance + 4 Efficiency
```
