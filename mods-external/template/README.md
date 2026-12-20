# Template (`template`)

The smallest useful tinkerglass mod; copy it to start a new one.
Set `platforms` in `mod.json` to the DJI platforms the mod supports, each with a SemVer range of firmware versions.

```sh
cp -r mods/template mods/my_mod        # then set "id" in mod.json and TG_MOD("my_mod")
./tg dev build --experimental              # alpha mods need opt-in; beta mods are included by default
./tg dev push my_mod                       # RAM install on the goggles, gone after a reboot
./tg logs -f --mod my_mod
```

Rules for code that runs inside `dji_glasses` are in [docs/mods.md](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/mods.md).

Its `home` in mod.json gives it a row on the goggles' Home (glyph, the reading while it is not
loaded); `template.c` writes `run/template/status` with `tg_status_store` once it runs, so the row
shows it live. [docs/mods.md, Home](https://github.com/tinkerglass-org/tinkerglass/blob/main/docs/mods.md#home) has the rest: cards, pills, footer
and logs.
