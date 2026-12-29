# Third-party software

The code in this repository is under the MIT licence (see [LICENSE](LICENSE)),
except for the parts listed first. The second list is downloaded by the build
and ends up in the firmware, but is not part of this repository.

## In this repository

| Part | Licence | Where |
|---|---|---|
| libvterm, Neovim's version, with changes: [neovim/libvterm](https://github.com/neovim/libvterm) commit `934bc2fbf21800ac3458a499df8820ca5fb45fd3` | MIT, © 2008 Paul Evans | [components/libvterm](components/libvterm/README.md) |
| mldsa-native 2.1.0, unchanged, checks ML-DSA-65 signatures: [pq-code-package/mldsa-native](https://github.com/pq-code-package/mldsa-native) commit `c9999d77599a9f0f0281ad745ad59a83f177b22c` | MIT (taken from its choice of Apache-2.0, ISC or MIT), © The mldsa-native and mlkem-native project authors | [components/mldsa](components/mldsa/README.md) |
| Terminal fonts, drawn from DejaVu Sans Mono and DejaVu Sans | Bitstream Vera and Arev licences, © Bitstream, Inc. and Tavmjong Bah | [main/fonts/LICENSE-DejaVu.txt](main/fonts/LICENSE-DejaVu.txt) |
| Code of conduct, adapted from the [Contributor Covenant](https://www.contributor-covenant.org) 2.1 | CC BY 4.0, © Organization for Ethical Source | [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md) |
| Board settings in `sdkconfig.defaults`, based on [M5Tab5-UserDemo](https://github.com/m5stack/M5Tab5-UserDemo) | MIT, © 2025 M5Stack Technology CO LTD | `sdkconfig.defaults` |

## Our own work

These are written for this project and are under its MIT licence. They are listed
so that nobody has to wonder where they come from.

- `components/ina226` and `components/rx8130` are this project's own drivers, written
  from the chips' datasheets (Texas Instruments' INA226, Epson's RX8130CE) for
  ESP-IDF's I2C API. From M5Stack's documentation and firmware they use
  *values* only: the I2C addresses, the shunt resistance and range of the
  Tab5's power monitor, and the backup-supply bits that M5Stack's `initBat()` sets.
  No source code of M5Stack's was copied.
- `site/assets/favicon.svg` and the recordings in `site/casts/` (made with this
  project's own terminal code) are own work.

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
