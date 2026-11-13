# ultrabolic

A desktop layout where windows shrink as they leave a focus band in the middle
of the screen, stay live and interactive, and park in the side “stashes” at a
fraction of their size.

The repository contains one implementation-neutral spec, three compositor
ports, shared test tooling and the original prototype/reference material.

## Quick start

```bash
mise tasks                     # every task, grouped by port
mise run hypr:build            # build the Hyprland plugin
mise run hypr:dev              # build + load a fresh plugin
mise run hypr:unit             # pure-math tests
mise run test:live:hyprland    # private nested Hyprland live suite
mise run kde:build             # KWin effect
mise run kde:test              # KWin field-math tests
mise run umbriel:build         # Umbriel layout patch
```

## Running sessions

Each compositor can run in its own `XDG_RUNTIME_DIR` and private D-Bus session,
so several of them can be up at once without sharing `wayland-*` sockets or
D-Bus names:

```bash
mise run session hypr --nested            # inside the current Wayland session
mise run session kwin --nested --detach   # bare nested KWin
mise run session umbriel --detach         # full DRM session from a text VT
mise run session list
mise run session stop kwin
```

See [docs/development/sessions.md](docs/development/sessions.md) for the state
layout, the Hyprland systemd/D-Bus publication hook and troubleshooting.

## Repository map

```
docs/                    specifications, port rules, status, history
  design/                requirements, shared interaction edge cases, input spike
  development/           debugging and testing method
  status/                index to per-port task lists
  docs/reference/        talk/forum source material
  docs/prototype/        interactive scale-field HTML reference

common/                  shared, implementation-neutral code and docs
  test-client/           Wayland test-pattern client, virtual pointer, window capture

scripts/
  run-session            isolated compositor sessions (runtime, D-Bus, state)

ports/
  hyprland/              Hyprland plugin (C++), dev scripts, live/unit tests
  kde/                   KWin/Plasma effect, dev scripts, benchmarks
  umbriel/               Umbriel layout patch, nested harness, tests

widgets/                 terminal and Spotify proof-of-concept widgets
```

Port-specific documentation lives next to each port:

- `ports/hyprland/README.md`
- `ports/kde/README.md`
- `ports/umbriel/README.md`

## Documentation

Start with [docs/README.md](docs/README.md) for the document map.

- [requirements.md](docs/design/requirements.md) — source of truth for behaviour.
- [interaction-edge-cases.md](docs/design/interaction-edge-cases.md) — the
  press/threshold/release, tiled-drag, focus-damage and popup-anchor cases every
  port must handle.
- [debugging-interaction-bugs.md](docs/development/debugging-interaction-bugs.md)
  — reproduce first; the first-pixel drag case study.
- [sessions.md](docs/development/sessions.md) — isolated compositor sessions,
  `run-session`, and the systemd/D-Bus environment hook.
- [Hyprland plan](ports/hyprland/PLAN.md) and [Hyprland TODO](ports/hyprland/TODO.md).
- [KDE TODO](ports/kde/TODO.md) and [Umbriel TODO](ports/umbriel/TODO.md).

## The field

`u` is how far a point sits outside the focus band, normalised so `u = 0` at the
horizon and `u = 1` at the screen edge.

```
s(u) = edgeScale ^ p(u)
p(u) = 4u² − 5u³ + 2u⁴        (p(0)=0, p(½)=½, p(1)=1, p′(0)=0, p′(1)=1)
```

At the default 2/3 focus band and edge scale 1/9:

| u | 0 | 0.25 | 0.5 | 0.75 | 1 |
|---|---|---|---|---|---|
| s | 1.000 | 0.674 | 0.333 | 0.183 | 0.111 |

## Configuration precedence

Highest first:

1. native compositor values explicitly set (Hyprland: `plugin:ultrabolic:*`)
2. `~/.config/hypr/ultrabolic.toml` / the port’s WM-local override
3. `~/.config/ultrabolic/config.toml` (shared)
4. built-in defaults

Files are optional. `common/config/config.toml` is the example to copy;
the same field constants are used by every port.

## Prototype

`docs/prototype/scale-field.html` is a single file, no build. It draws the
field, the warped grid, iso-scale contours, a ruler and three draggable proxy
windows. Keys: `H` panel, `W` wallpaper, `P` export PNG, `F` fullscreen,
`R` reset.

## License

Ultrabolic is licensed under the **GNU GPL, version 3 or later**
(GPL-3.0-or-later). See [LICENSE](LICENSE) and [NOTICE](NOTICE).

Exception: [`ports/umbriel/0001-ultrabolic-layout-mode.patch`](ports/umbriel/0001-ultrabolic-layout-mode.patch)
is MIT ([ports/umbriel/LICENSE](ports/umbriel/LICENSE)) so it stays upstreamable
to Umbriel. Everything else is GPL-3.0-or-later.
