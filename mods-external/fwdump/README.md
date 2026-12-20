# Firmware Dump (`fwdump`)

Copies the goggles' filesystems to the SD card: the root and every filesystem on the internal
storage, except the media partition with the recordings. Its page (More → tinkerglass → Mods →
Firmware Dump) has two buttons:

| Button | Writes | Use |
|---|---|---|
| **rootFS** | `rootfs.tar`: the files of every source filesystem, each at its mount point (owners, modes, links, device nodes, SELinux labels as pax `SCHILY.xattr.security.selinux` records) | browse or diff files: `tar -xpf rootfs.tar` (GNU tar: add `--xattrs --selinux` for the labels) |
| **raw** | an image of the block device under each source filesystem, byte for byte (`<mount>.img`: `/system` → `system.img`, `/vendor` → `vendor.img`, `/data` → `data.img`) | mount on a PC: `mount -o ro,loop system.img /mnt` |

The sources are found when a dump starts: `/`, then every filesystem `/proc/mounts` lists on a
block device (such as `/system`, `/vendor`, `/data`), each once. Virtual filesystems (`/proc`,
`/sys`, `/dev`, tmpfs, fuse) are never read: their files are the kernel's and the hardware's,
and reading them can block or act. Left out as well are the internal media partition
(`/mnt/media_rw/emulated`) and the SD card, where they are mounted and wherever the same
filesystem is mounted again. On the Goggles 3 (01.00.1600) `/` is a ramdisk with no block
device, so **raw** has no `root.img`; `system.img` is the dm-verity device `dm-0`, the verified
ext4 filesystem without its hash tree.

Below the buttons, a switch per filesystem picks what both buttons dump: `/ (ramdisk)`,
`/system`, `/vendor`, `/data`, `/blackbox`, `/blackbox/upgrade`, `/cache`, `/cali`,
`/factory_data`, and **Other filesystems** for any not in that list. All are on except
`/blackbox`, DJI's flight and system logs (several GB), and `/blackbox/upgrade`, a filesystem of
its own mounted inside it with a switch of its own. They take effect at the next press, and a
filesystem switched off is skipped wherever it is mounted.

**raw** copies filesystems that are mounted and in use: `/data` and the logs change while they
are read, so their images are only as consistent as after a power cut (`e2fsck` may have to fix
them), and if `/data` is encrypted its image holds encrypted files. **rootFS** reads them through
the mounted filesystem instead; a file that changes meanwhile is stored at its size when the
dump reached it.

Each dump goes to `dump/<YYYY-MM-DD>_<rootfs|raw>/` on the card (`-2`, `-3`, … when that
name exists), named after the goggles' clock; `info.txt` next to it says what was read. A dump
is written into a hidden `.<name>.partial` folder and renamed only when it is complete; the
next dump removes what an interrupted one left.

Before it writes anything it checks that an SD card is mounted at `/mnt/media_rw/sdcard0` (in
`/proc/mounts`, a filesystem of its own, not read-only), creates `dump/` if it is missing, and
compares the card's free space with the size of the dump. Where the card's filesystem ends a
file (4 GiB on FAT32), the output continues in numbered parts (`root.img.000`, `.001`, …): join
them with `cat root.img.* > root.img`.

Progress and the result show on the mod's page and its Home row; `run/fwdump/dump.log` (Logs →
Dump) has the details. One dump runs at a time; another press while it runs is ignored.

## What it touches

- Reads only: the source filesystems above (`contract.json` `dump`: `root`, `exclude`, and the
  switches' mount points and defaults in `fs_*`, the same as `mod.json` `config`), each
  without crossing into another mount, and for **raw** their block devices (found by `st_dev`
  in `/sys/dev/block`, so the dm-verity device under `/system` too). It opens them read-only
  and never mounts anything.
- Writes only: the `dump/` folder on the card and its own run folder.
- Runs as its own process at the lowest CPU and I/O priority, and drops what it read and wrote
  from the page cache as it goes, so the UI stays responsive.

The dump contains DJI's firmware and, from `/data`, your goggles' own settings, pairings and
keys: keep it to yourself, and never commit any of it to this repository (AGENTS.md).

## Developing and testing locally

Clone the [tinkerglass](https://github.com/tinkerglass-org/tinkerglass) platform repository (requires Node ≥ 24, pnpm, and Android NDK r25+) and place your mod checkout under `mods-external/`:

```sh
git clone https://github.com/tinkerglass-org/tinkerglass
git clone https://github.com/<owner>/<your-mod-repo> tinkerglass/mods-external/<your_id>
cd tinkerglass && pnpm install
```

External checkouts in `mods-external/` are picked up automatically regardless of `maturity`:

```sh
pnpm test                     # mods/fwdump/test: needs Linux and cc (./tg dev test elsewhere)
./tg dev build --only=fwdump                    # compile platform + local mods in mods-external/
./tg dev push fwdump            # RAM install on the goggles (gone after a reboot)
./tg logs -f --mod fwdump       # follow your mod's logs
./tg web                           # local web app with live rebuilds of mods-external/
```

To build a standalone marketplace release archive (`out/tinkerglass-mod.zip`) locally:

```sh
./tg dev pack --dir=mods-external/<your_id>
# if your mod has a web panel:
./tg dev panel --dir=mods-external/<your_id>
./tg dev pack --dir=mods-external/<your_id> --panel="$PWD/out/panels/<your_id>"
```

## Publishing to the marketplace

1. **Add the repository topic:** in your GitHub repository's **About** settings, add the topic `tinkerglass-mod`. The mod proxy and CLI reject repositories without it.
2. **Keep [`.github/workflows/ci.yml`](.github/workflows/ci.yml):** it runs tinkerglass's reusable `mod-build.yaml` on pushes/PRs and `mod-release.yml` on `v*` tags (pinned to a `tinkerglass-org/tinkerglass` commit SHA).
3. **Tag a release:** set `"version"` in `mod.json` to a plain SemVer version (no prerelease suffix), commit, and push a matching `v<version>` tag:

   ```sh
   git tag v0.1.0
   git push origin main v0.1.0
   ```

   CI validates `mod.json`, builds `tinkerglass-mod.zip` (including any `web.panel`), attaches a GitHub Actions build-provenance attestation, publishes the GitHub release, and announces it to `https://api.tinkerglass.org`.

### Trust and visibility

By default, the tinkerglass web app and CLI only list and install mods built in `tinkerglass-org` or attested by tinkerglass maintainers.

- Anyone can test or install third-party mods immediately by enabling **Developer mode → Show and install untrusted mods** in the web app (or passing `--allow-untrusted` to `./tg mod`).
- Maintainers can vouch for a third-party release with `./tg mod attest <repository-url>`, which makes that release trusted in the default catalog.
- Mods can also be added to the [`tinkerglass-org`](https://github.com/tinkerglass-org) GitHub organization on request so their releases are trusted by default.

## Further reading

- [Writing a mod (`docs/mods.md`)](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/mods.md) — `mod.json` schema, rules for code inside `dji_glasses`, web panels, contracts, and the hub
- [Home and status files (`docs/mods.md#home`)](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/mods.md#home) — cards, pills, footer, and logs
- [Local mod development (`docs/dev.md#local-mod-checkouts`)](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/dev.md#local-mod-checkouts) — toolchain setup, live web panels, and testing
