# Testing

Tests are split into layers so a port can be checked without a full desktop and
without guessing from end-state screenshots.

## Layers

1. **Pure math** — no compositor. Field curve, bands, drag solver, clamp,
   coordinate conversions. Runs in CTest / a normal test runner.
   Hyprland: `ports/hyprland/tests/test_math.cpp`.
2. **Shared protocol clients** — `common/test-client/`:
   - `ultrabolic-test-client`: deterministic test pattern, pointer-event log,
     right-click popup, optional CSD geometry inset.
   - `ultrabolic-vpointer`: scripted absolute/relative pointer and buttons.
   - `ultrabolic-window-capture`: pristine toplevel capture through
     `ext-image-copy-capture`.
3. **Live port suites** — a private nested/headless compositor per port:
   - Hyprland: `ports/hyprland/tests/run.py` (`mise run test:live:hyprland`)
   - KWin: `ports/kde/tests/bench.py` + `ports/kde/dev/nest.sh` smoke
   - Umbriel: `ports/umbriel/tests/run.py` (`mise run umbriel:live`)
4. **Benchmarks** — CPU/commit-rate comparisons, not correctness gates:
   - `mise run hypr:bench`, `mise run kde:bench`, `mise run umbriel:bench`

## Rules for live tests

- Use the shared test-pattern client and virtual pointer; pixel assertions, not
  screenshots reviewed by eye.
- Capture **during** a gesture as well as after it. End-state-only assertions
  miss constant offsets and first-event jumps.
- Keep the compositor isolated from the user's session. Do not steal keyboard or
  pointer focus; restore it if the environment forces a focus change.
- Do not run two live suites at once; the Hyprland harness locks `/tmp/ubt`.
- A flaky harness is a bug in the harness. Add retries/forced-damage, not looser
  assertions.

## Common edge cases

Every port suite must cover the list in
[`../design/interaction-edge-cases.md`](../design/interaction-edge-cases.md):
press with no movement, threshold, first motion, fast drag, release, tiled drag,
focus damage, popup anchor/flip/CSD, and turning the field off.

Use [`../development/debugging-interaction-bugs.md`](debugging-interaction-bugs.md)
before adding a fix for a live interaction bug.
