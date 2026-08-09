# `plugins/` — Rust LV2 plugins on `/data`

Clones, cross-compiles and installs [Dave Mollen's](https://github.com/davemollen)
LV2 plugins into `/data/mod/lv2` on the device. Twenty bundles, every one of them
with a real MOD pedal UI.

```sh
plugins/build-plugins.sh                            # build everything in plugins.list
plugins/build-plugins.sh dm-Reverb dm-Fuzz          # build a subset
plugins/build-plugins.sh --deploy root@HOST         # build everything, then install
plugins/build-plugins.sh --update [name...]         # re-pin plugins.list to upstream HEAD
plugins/build-plugins.sh --list
```

Unlike `tools/*/build.sh`, the deploy host is not a bare trailing argument —
plugin names are positional here too, so it needs `--deploy`.

Deploying does not restart anything; the script prints the line to run. Restart
`mod-host` **before** `mod-ui` — `S66modui` refuses to start while mod-host is
down, and each builds its lilv world once at process start:

```sh
ssh root@HOST '/etc/init.d/S65modhost restart && /etc/init.d/S66modui restart'
```

## Why this is outside Buildroot

Plugins live on the data partition, not in the image, so they can be added and
removed without reflashing and they survive an A/B upgrade. `/data/mod/lv2` is
the only writable directory in `LV2_PATH` — both `S65modhost` and `S66modui`
export `LV2_PATH="/usr/lib/lv2:/data/mod/lv2"`. See
[`../Buildroot/README.md`](../Buildroot/README.md) for the rest of the
`/data/mod` layout.

`tools/modplugins/` does the same job for MOD Audio's C/C++ plugin forks. This
tree is separate because these plugins are Rust and need a toolchain that
neither the host nor Buildroot provides.

## Why these plugins

Every bundle carries `modgui.ttl` **and** a `modgui/` asset directory in-tree
(pedal art, knob graphics, stylesheet, icon HTML), so mod-ui renders a real pedal
instead of generic sliders. That is the whole reason this tree exists — 126 of
the bundles already on the device have no `modgui` at all.

## `plugins.list`

`<name> <git url> <pinned commit>`, one per line, `#` comments. Pins are exact
commits, so a rebuild is reproducible; `--update` re-resolves them with
`git ls-remote` (not the GitHub API — no rate limit, no auth) and rewrites the
file in place.

The name is only a label. **The bundle directory and the shared-object name are
derived from the checkout**, never recorded here: the bundle is the single
`lv2/*.lv2` in the tree and the `.so` is whatever that bundle's `manifest.ttl`
declares as `lv2:binary`. If upstream renames either, the build fails instead of
shipping a bundle whose TTL points at nothing.

## The toolchain

Bootstrapped into `plugins/build/rust` with `RUSTUP_HOME` and `CARGO_HOME`
pointed there, so `~/.rustup` and `~/.cargo` are never touched and
`rm -rf plugins/build/rust` is a complete reset. The whole `plugins/build/` tree
costs about 1.3 GB and is gitignored.

The link step goes through the same aarch64 gcc that built the rootfs
(`CARGO_TARGET_AARCH64_UNKNOWN_LINUX_GNU_LINKER`), so the result is
ABI-identical to the image by construction. Upstream's `.cargo/config.toml` sets
`panic = "abort"`, which also keeps unwinder symbols out of the `.so`; the
finished bundles need only `libc.so.6`, `libm.so.6` and `libgcc_s.so.1`.

## Two things that will waste your time if you do not know them

- **Seven of these need nightly Rust.** `dm-SpaceEcho`, `dm-Reverb`,
  `dm-TubeScreamer`, `dm-Rat`, `dm-BigMuff`, `dm-Fuzz` and `dm-Shredmaster` open
  their DSP crate with `#![feature(portable_simd)]`. Upstream's own Buildroot
  fragments handle this by flipping the default toolchain around the cargo call
  (`rustup default nightly` … `rustup default stable` in `dm-spaceecho.mk`). This
  script does not: one pinned dated nightly builds all twenty, and nightly
  compiles the stable-only crates perfectly well. The date is pinned
  (`RUST_TOOLCHAIN` at the top of the script) because a bare `nightly` will
  eventually stop compiling code this old.

- **One shared `CARGO_TARGET_DIR` for all twenty.** They are separate cargo
  workspaces that all depend on the same `rust-lv2` fork. Without sharing, that
  dependency and the std glue are rebuilt once per plugin and the tree costs
  several GB instead of 239 MB. The cdylib package names are unique
  (`dm_graindelay`, `dm_space_echo`, …) so the outputs cannot collide.

## What is built

| Bundle | |
|---|---|
| `dm-GrainDelay` | granular delay |
| `dm-TimeWarp` | granular delay, looper and sampler with time stretch |
| `dm-SpaceEcho` | delay and reverb |
| `dm-Reverb` | reverb |
| `dm-Repeat` | multi-tap delay |
| `dm-Reverse` | reverse delay |
| `dm-Stutter` | stuttering delay |
| `dm-Whammy` | pitch shifter |
| `dm-Octaver` | octave down |
| `dm-Vibrato` | vibrato |
| `dm-LFO` | LFO modulation source |
| `dm-EnvelopeFollower` | envelope follower |
| `dm-Seq` | MIDI sequencer |
| `dm-TubeScreamer`, `dm-SD1` | overdrive |
| `dm-Rat`, `dm-DS1`, `dm-BigMuff`, `dm-Shredmaster` | distortion |
| `dm-Fuzz` | fuzz |

All twenty are GPL-3.0 upstream. The bundles are loaded by `mod-host` at
runtime and are not linked into anything in the image.
