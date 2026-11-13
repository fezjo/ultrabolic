# Shared configuration template

`config.toml` is the shared ultrabolic configuration template used by every
port. The repository copy is the source of truth for defaults and key names.
Ports may embed or read it at build time; the user's active files are:

1. the WM-local override (for example `~/.config/hypr/ultrabolic.toml`)
2. `~/.config/ultrabolic/config.toml`

Both are optional. Editing the active file is hot-reloadable; the plugins also
accept an explicit reload command.
