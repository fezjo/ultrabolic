# Isolated compositor sessions

Testing two compositor ports on one machine used to mean starting Hyprland,
Plasma and Umbriel in the same user session. They then shared:

- `XDG_RUNTIME_DIR`, so each compositor created `wayland-N` in the same
  directory and `wayland-0` was the implicit fallback for every client;
- one D-Bus session bus, so D-Bus activated services (portals, KDE session
  services, single-instance apps) were visible to all of them; and
- one `systemd --user` environment, which only names the socket of whichever
  compositor last published it (usually a dead one after a restart).

A window then opens on "a random compositor": it followed the stale
`WAYLAND_DISPLAY` inherited by the process that launched it.

## The rule

A compositor owns three things:

1. a private `XDG_RUNTIME_DIR`, which gives it `wayland-0` and its own D-Bus
   socket without colliding with any other session;
2. a private D-Bus session bus (started with `dbus-run-session`), so activated
   services belong to that session; and
3. an environment that is exported to clients it starts (`WAYLAND_DISPLAY`,
   `DISPLAY`, `DBUS_SESSION_BUS_ADDRESS`).

The private bus has no systemd user manager, so `run-session` builds a private
D-Bus service directory from the standard service files: it removes
`SystemdService=` and resolves a bare `Exec=` command to an absolute path.
D-Bus activation then starts the application directly. Services whose file has
no `Exec=` remain systemd-only and must be started explicitly. This is what
makes portals, single-instance applications and launchers such as Ghostty work
inside a session that uses Plasma's classic boot. Ghostty's desktop entry is
`DBusActivatable=true`, and its service file uses `SystemdService=`; without
the sanitized directory the launcher reports
`Failed to execute program com.mitchellh.ghostty`.

`scripts/run-session` does all three. State lives in
`${XDG_RUNTIME_DIR:-/tmp}/ultrabolic-sessions/<compositor>/`:

```
runtime       symlink to the private XDG_RUNTIME_DIR
config/       private XDG_CONFIG_HOME (optional)
cache/        private XDG_CACHE_HOME
state/        private XDG_STATE_HOME
pid           compositor pid
bus           private D-Bus address
socket        Wayland socket name inside runtime/
display       Xwayland display, if one was started
session.log
```

The runtime directory itself lives at `/run/user/<uid>/u/<8 hex>`
(`ULTRABOLIC_RUNTIME_ROOT` overrides the parent). It is deliberately short:
Hyprland builds its IPC socket path as
`$XDG_RUNTIME_DIR/hypr/<40-byte signature>/.socket.sock`, and Unix sockets are
limited to 108 bytes. A deep path such as
`…/ultrabolic-sessions/hypr/runtime/…` makes Hyprland log `path is too long`
and disables `hyprctl` for that instance.

Audio deliberately stays on the host runtime through `PIPEWIRE_RUNTIME_DIR`,
and `HOME`/`XDG_DATA_HOME` remain shared.

An isolated Plasma session uses Plasma's "classic boot": `startplasma-wayland`
asks `org.freedesktop.systemd1` on the session bus whether systemd boot is
available, and the private bus has no systemd. That is what keeps the session
out of the shared `systemd --user` manager.

## Commands

```bash
# full DRM/VT sessions: start from a text VT, one per VT
scripts/run-session hypr
scripts/run-session kde
scripts/run-session niri
scripts/run-session umbriel

# nested inside the current Wayland session (visible as a window)
scripts/run-session hypr --nested
scripts/run-session niri --nested
scripts/run-session kwin --nested --detach

# manage a session
scripts/run-session list
scripts/run-session status kwin
scripts/run-session stop kwin
scripts/run-session reap

# run a client in a session, or inspect its environment
scripts/run-session exec kwin -- foot
eval "$(scripts/run-session env kwin)"
```

The same is available through mise:

```bash
mise run session hypr --nested
mise run session kwin --nested --detach
mise run session status kwin
mise run session stop kwin
```

Port tasks use the runner too:

| Task | Session |
|---|---|
| `mise run hypr:session` | `run-session hypr` |
| `mise run kde:tty` | `run-session kde` with the effect prepared |
| `mise run umbriel:session` | `run-session umbriel` |
| `mise run kde:nest` | headless nested KWin (`kwin_wayland --virtual`) |
| `mise run umbriel:run` | nested Umbriel in a private runtime dir |

`--isolate-config` gives the session a throwaway `XDG_CONFIG_HOME`; without it
the real `~/.config` is used, which is what a daily Hyprland/Umbriel session
needs. `--config-home DIR` selects a specific config directory.

The chosen config home is stored in `$STATE/config-home` for
`status`/`env`/`exec`, but a new start without `--isolate-config` or
`--config-home` forgets it and goes back to the current `XDG_CONFIG_HOME`
(usually `~/.config`). A one-off isolated run therefore cannot silently make
every later start use the throwaway config.

`kde` cannot nest; use `kwin --nested` for a nested KDE compositor. `niri`
nests through its winit backend when `WAYLAND_DISPLAY` is set. A full niri
session is started with `niri --session`; a nested one is started without it.

A session started with an explicit `--state` is a fixture: it stops itself after
`ULTRABOLIC_SESSION_MAX_LIFETIME` seconds (default 7200) or after
`ULTRABOLIC_SESSION_IDLE_TIMEOUT` seconds (default 1800) without a client on its
Wayland socket and without a `run-session` command against its state. Set either
to 0 to disable that limit. `run-session reap` stops fixtures that are already
past the lifetime limit. A session in the compositor's default state (with or
without `--detach`) is that compositor's own session and is never expired
automatically.

## Publishing the environment (Hyprland)

A private D-Bus bus is enough for clients that the compositor starts itself,
and the private service directory makes Exec-based D-Bus activation work.
Applications that systemd activates as units (rather than through a D-Bus
service file) still read the `systemd --user` environment. Hyprland started
from a bare TTY does not update it, so after a compositor restart those
applications keep the old socket name.

`ports/hyprland/dev/session-env.sh` fixes that:

```bash
mise run hypr:install-session-env   # installs ~/.config/hypr/session-env.sh
```

and `~/.config/hypr/hyprland.lua` calls it from the start/shutdown hooks:

```lua
hl.on("hyprland.start", function()
  hl.exec_cmd("$HOME/.config/hypr/session-env.sh")
end)
hl.on("hyprland.shutdown", function()
  hl.exec_cmd("$HOME/.config/hypr/session-env.sh --clear")
end)
```

It imports `WAYLAND_DISPLAY`, `DISPLAY`, the XDG session variables, cursor
settings and `HYPRLAND_INSTANCE_SIGNATURE` into the systemd user manager and
the D-Bus activation environment, then restarts the portals if they were
already running. On shutdown it clears the variables only if they still name
this instance, so it cannot clobber another session.

This is the same publication Umbriel performs in
`Server::sessionEnvironmentCommand()`.

## Troubleshooting

- `run-session status <comp>`: is the pid alive, which socket and display?
- `run-session env <comp>`: what will a client in that session inherit?
- `session.log`: compositor output.
- `systemctl --user show-environment | grep -E 'WAYLAND|DISPLAY'`: what
  D-Bus activated applications will use. It should name the compositor you are
  looking at, and the socket must exist in that session's `runtime/`.
- `ss -xlp | grep wayland`: every live socket and its owner.
