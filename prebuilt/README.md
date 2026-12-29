# Ready-built programs

These are the only programs in this repository that are not built from source.
The image build copies them into the image.

| Item | What it is | License |
|---|---|---|
| `pusalp1/` | The LP1 looper (64-bit), its drum sounds and patterns | Proprietary, `LICENSE.txt` |
| `lv2lp1.lv2/` | The LP1 looper as an LV2 pedal (64-bit) | Proprietary, `LICENSE.txt` |
| `lpupgrade` | The USB stick upgrader (32-bit, static), with the 32-bit `pusalp1` inside | Upgrader: source in `tools/legacy-upgrade`, see `LICENSES.md`. The `pusalp1` inside: proprietary, `LICENSE.txt` |

`lpupgrade` carries the 32-bit `pusalp1` so that a failed upgrade, or a later
rollback, can put LoopPad_OS back as it was.

The WiFi firmware is in
`Buildroot/board/looppad_jack/rootfs-overlay/lib/firmware`, with its license.
