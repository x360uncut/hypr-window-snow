# hypr-window-snow

Interactive, destructible snowdrifts resting on top of your Hyprland windows.

![Preview](assets/preview.png)

## Features

- **Procedural randomized snowdrifts** on every window roof with soft 3D shading and rounded-corner tapering
- **Cursor interaction**: brush your mouse across a window's top edge to scatter snow chunks and carve dents that slowly regrow into new random shapes
- **Avalanche on workspace switch / close**: switching workspaces or closing/minimizing a window drops its snowdrift straight down from the exact coordinates it was resting on
- **Window shake**: dragging a window violently knocks loose snow off the roof
- **Z-order occlusion**: snow caps are clipped cleanly behind overlapping windows
- **0% idle GPU overhead**: only schedules monitor damage while particles are falling, workspaces are sliding, or dented snow is regrowing

## Requirements

- Hyprland `0.57.x` (uses `CRenderPass` / `IPassElement` and `Event::bus()->m_events.render.stage`)
- Hyprland development headers (`hyprland` package with headers on Arch Linux)
- `g++` with C++23 support, `pkg-config`, `pixman`, `libdrm`

## Install via hyprpm

```bash
hyprpm add https://github.com/x360uncut/hypr-window-snow
hyprpm enable snow-physics
```

## Build & Install Manually

```bash
git clone https://github.com/x360uncut/hypr-window-snow
cd hypr-window-snow
make
make install
```

Load it in your `hyprland.conf`:

```ini
exec-once = hyprctl plugin load ~/.config/hypr/plugins/snow/snow.so
```

Or in `hyprland.lua`:

```lua
hl.exec_cmd("hyprctl plugin load " .. os.getenv("HOME") .. "/.config/hypr/plugins/snow/snow.so")
```

## License

MIT
