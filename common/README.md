# Shared test tools

These are implementation-neutral Wayland clients. The Hyprland harness is in
`ports/hyprland/tests/`; the KWin and Umbriel ports can reuse the same binaries and
the same pattern.

## Shared field math

`common/field/field_math.h` holds the compositor-independent scale field:
`exponent()`, `bandsPx()`, `scaleAt()` and `solveFieldScale()`. It is a
header-only module in `ultrabolic::math`, templated on any shape type with
`left`/`center`/`right`/`edge` members. The KDE port uses it directly; the
Hyprland port still has a copy while its widget work settles and can switch to
the shared functions later.

The shared solver contains the exact-root bisection fix: a sample that lands
exactly on a root is no longer treated as belonging to the opposite sign. The
KDE `field-math` and `highlight-band` CTest targets exercise it.

## Build

```bash
mise run client:build
# or
make -C common/test-client -j
```

Outputs:

- `build/ultrabolic-test-client` — xdg-shell test-pattern window. Logs pointer
  `enter`/`motion`/`button` events as JSON lines and can open a right-click
  popup with `BTN_RIGHT`. The pattern has a white outer border, red inner
  border, four coloured corner markers, a 2×2 checkerboard, 1 px stripe blocks
  and a 16 px checkerboard, so clipping and downscale quality are measurable.
- `build/ultrabolic-vpointer` — `zwlr_virtual_pointer_v1` injector. Reads
  commands from stdin: `move X Y`, `motion DX DY`, `press BTN`, `release BTN`,
  `click BTN`, `sleep MS`, `quit`.
- `build/ultrabolic-window-capture` — captures one foreign toplevel through
  `ext-image-copy-capture` and writes a PPM. Used to prove that a window capture
  is the client's full buffer, not the field-scaled screen box.

## Usage in another port

All clients speak plain Wayland, so a KWin or Umbriel harness only needs to:

1. start its own nested session,
2. set a solid background,
3. launch `ultrabolic-test-client --app-id ... --events ... --state ...`,
4. inject input with `ultrabolic-vpointer`,
5. capture with the compositor's normal screenshot tool, or use
   `ultrabolic-window-capture` for a pristine window image.

The test pattern colours are constants in `ports/hyprland/tests/harness.py`
(`PIXEL_*`).

## Shared configuration

The config template used by every port lives in `common/config/config.toml`; see `common/config/README.md`.
