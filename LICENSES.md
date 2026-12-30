# Licenses

This repository holds parts with different licenses. A file's own notice, or the
license file next to it, always decides.

| Part | License | Copyright |
|---|---|---|
| Build system, scripts and image configuration, unless listed below | GPL-2.0-or-later, [`LICENSE`](LICENSE) | Robert Amstadt |
| `Buildroot/package/looppad-pad` (`padd`, the pad and Launchpad program) | LGPL-2.1-or-later | Robert Amstadt |
| `Buildroot/package/looppad-midi-router` | LGPL-2.1-or-later | Robert Amstadt |
| `Buildroot/package/looppad-soundcard` (kernel driver) | GPL-2.0 | Robert Amstadt |
| `Buildroot/package/looppad-growdata` | LGPL-3.0-or-later | Robert Amstadt |
| `Buildroot/package/mod-ui/*.patch` | AGPL-3.0-or-later, as mod-ui | MOD Audio; changes by Robert Amstadt |
| Patches for mod-host | GPL-3.0-or-later, as mod-host | MOD Audio; changes by Robert Amstadt |
| Other patches | The license of the program they change | Its authors |
| `tools/legacy-upgrade` (USB upgrader) | See each file; `src/bcmhw.c` is LGPL-3.0-or-later, `src/pad_led.c` LGPL-2.1-or-later, the rest GPL-2.0-or-later | Robert Amstadt |
| `prebuilt/pusalp1`, `prebuilt/lv2lp1.lv2`, and the `pusalp1` inside `prebuilt/lpupgrade` | **Proprietary**, [`prebuilt/LICENSE.txt`](prebuilt/LICENSE.txt) | Robert Amstadt / Looperlative |
| WiFi firmware | [Its own licenses](Buildroot/board/looppad_jack/rootfs-overlay/lib/firmware) | Cypress and others |

`prebuilt/lpupgrade` is linked with
[libtomcrypt and libtommath](https://github.com/libtom) (Unlicense) and the
[GNU C Library](https://www.gnu.org/software/libc/) (LGPL-2.1-or-later). Its
source and build script are in `tools/legacy-upgrade`, so you can link it again
with another version of these libraries.

The image also contains many free programs that the build downloads, such as
Linux, JACK, mod-host, mod-ui and the pedals. To collect their sources and
license texts, run `make O=../output legal-info` in `Buildroot/build/buildroot`.
