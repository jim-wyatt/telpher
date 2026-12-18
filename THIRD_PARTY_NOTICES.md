# Third-party software

The code in this repository is under the MIT licence (see [LICENSE](LICENSE)),
except for the parts listed first. The second list is downloaded by the build
and ends up in the firmware, but is not part of this repository.

## In this repository

| Part | Licence | Where |
|---|---|---|
| libvterm, Neovim's version, with changes | MIT, © 2008 Paul Evans | [components/libvterm](components/libvterm/README.md) |
| Terminal fonts, drawn from DejaVu Sans Mono and DejaVu Sans | Bitstream Vera and Arev licences, © Bitstream, Inc. and Tavmjong Bah | [main/fonts/LICENSE-DejaVu.txt](main/fonts/LICENSE-DejaVu.txt) |
| Board settings in `sdkconfig.defaults`, based on [M5Tab5-UserDemo](https://github.com/m5stack/M5Tab5-UserDemo) | MIT, © 2025 M5Stack Technology CO LTD | `sdkconfig.defaults` |

## Downloaded by the build

Exact versions are in `dependencies.lock`. After a build each component's own
licence file is in `managed_components/`.

| Part | Licence |
|---|---|
| [libssh](https://www.libssh.org/) 0.12 | LGPL-2.1, some files BSD and MIT |
| [esphome/wireguard](https://components.espressif.com/components/esphome/wireguard) | BSD-3-Clause |
| [libsodium](https://libsodium.org/) | ISC |
| ESP-IDF, ESP-Hosted, the Tab5 board package and Espressif's drivers | Apache-2.0 |
| Mbed TLS (part of ESP-IDF) | Apache-2.0 or GPL-2.0-or-later |
| lwIP, FreeRTOS, picolibc and others in ESP-IDF | BSD, MIT and similar, see [ESP-IDF's list](https://docs.espressif.com/projects/esp-idf/en/stable/esp32p4/COPYRIGHT.html) |

## If you pass on ready-made firmware

libssh is linked into the image, so the LGPL asks more of you than passing on
this source does: among other things, say that libssh is in it, include its
licence, and provide its source and what is needed to link the firmware with a
changed libssh. The full text is in the `COPYING` file of libssh. This
repository contains source code only.
