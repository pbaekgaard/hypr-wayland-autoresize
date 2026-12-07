# hypr-wayland-autoresize

Hyprland plugin that lets floating and pseudotiled Wayland windows auto-resize when the client changes resolution (for example, QEMU with `-display sdl,gl=on` switching guest modes during boot, without falling back to `SDL_VIDEODRIVER=x11`).

## Why

Hyprland sets `XDG_TOPLEVEL_STATE_MAXIMIZED` and `XDG_TOPLEVEL_STATE_TILED_*` on Wayland windows by default and ignores post-map Wayland geometry changes in `CWindow::onGeometryChanged`. Because of this, clients like SDL3 treat even floating and pseudotiled windows as constrained/maximized and refuse programmatic resizes.

This plugin uses Hyprland's public event/signal API (no binary function hooks) to:

1. Clear `MAXIMIZED` and `TILED_*` states on floating and pseudotiled, non-fullscreen Wayland windows (and restore them when regularly tiled).
2. Watch `geometryChanged` and `commit` signals and resize floating windows via `g_layoutManager->setTargetGeom` (centered and clamped to the monitor work area) or pseudotiled windows via `ITarget::setPseudoSize` (clamped to the tile size), while ignoring interactive drags and in-flight compositor configures.

## Build & Install

### With `hyprpm`

```bash
hyprpm add https://github.com/pbaekgaard/hypr-wayland-autoresize
hyprpm enable wayland-autoresize
```

### Manual build & install

Requires Hyprland headers (`pkg-config hyprland`) and a C++23 compiler.

```bash
make install
```

This installs:
- `~/.local/lib/hypr-wayland-autoresize.so`
- `~/.local/bin/hypr-wayland-autoresize-load`

## Auto-Load & Auto-Rebuild

`hypr-wayland-autoresize-load` checks Hyprland's `Version ABI string` against `~/.local/lib/hypr-wayland-autoresize.abi`. Whenever Hyprland is upgraded, it automatically rebuilds and reinstalls the plugin before loading it.

In Hyprland Lua config (`~/.config/hypr/autostart.lua`):

```lua
hl.on("hyprland.start", function()
  hl.exec_cmd("hypr-wayland-autoresize-load")
end)
```

Or in `hyprland.conf`:

```ini
exec-once = hypr-wayland-autoresize-load
```
