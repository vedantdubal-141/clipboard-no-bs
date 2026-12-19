# clip

A clipboard manager with the same philosophy as [wall-carousel](../wall-carousel):
small C programs, no desktop-environment dependency, the same behaviour on
X11 and Wayland, and a picker that looks good without a 500 MB framework.

```
clipd              daemon: watches the clipboard, keeps the history
clip-ui            picker: search, preview, pin, copy back (Raven UI)
```

## How it works

`clipd` is a small daemon with no GUI:

* **Wayland**: speaks `ext-data-control-v1` itself (libwayland, the protocol
  XML is in `protocols/`). Works on niri, Hyprland, Sway, River, wlroots and
  anything else exposing data-control. GNOME refuses background clipboard
  access by design, so no daemon can work there without an extension.
* **X11**: a plain XCB window with XFIXES selection events, reading TARGETS,
  UTF8_STRING, image/png and INCR transfers. No `xclip`/`clipnotify` needed.
* Everything is stored under `~/.local/share/clip` (override: `CLIP_DIR`):
  `index.tsv` (newest first) and `blobs/<sha256>` for the payloads.
  Deduplicated by content, capped at 1000 entries / 512 MB, pinned entries
  are never pruned.
* A control socket at `$CLIP_DIR/clip.sock` for the picker:
  `LIST`, `PIN <hash> <0|1>`, `DELETE <hash>`, `CLEAR` (keeps pinned).

`clip-ui` is a Raven window (GTK-free, Vulkan): a search field, a thumbnail
list, an expanded preview of the selected entry whose size follows the
image's own aspect ratio, Pin/Unpin and Copy, and Clear all.
Copying hands the payload to a tiny holder (`wl-copy` on Wayland, `xclip` on
X11) so the clipboard survives the picker closing.

## Docs

Full documentation lives in [doc/](doc/README.md): architecture, clipboard
backends, the picker, build, WM integration, troubleshooting and roadmap.

## Install

```sh
./install.sh     # deps, build, install to ~/.local/bin, wire the WM keybind
```

Works on Arch, Debian/Ubuntu, Fedora and openSUSE; wires niri, Hyprland,
mango, sway, i3, awesome, openbox and bspwm. See [doc/build.md](doc/build.md).

## Build

```sh
make            # clipd -> build/clipd
cd ui && make   # clip-ui (Raven SDK in ../raven-sdk)
```

Dependencies: `gcc`, `make`, `pkg-config`, `libwayland`, `wayland-protocols`,
`libxcb`, `libxcb-xfixes`, `libx11`, `wayland-scanner`, `wl-clipboard`/`xclip`
for copying back, ImageMagick for thumbnails and image dimensions, and a
Vulkan loader + GPU driver (Raven renders with Vulkan). The Raven SDK is
vendored in `raven-sdk/gnu-static/`, so no download is needed.

## Run

```sh
build/clipd --dir ~/.local/share/clip &
ui/clip-ui
```

At login, start the daemon from your WM (niri):

```kdl
spawn-at-startup "clipd"
bind Mod+V { spawn "clip-ui"; }
```

The picker is a fixed-size borderless window, so niri floats it on its own.
Key `app.quit`/`Escape` closes it; arrows move, Enter copies, `Ctrl+P` pins.

## Picker tabs

The picker has the clipboard list plus favorites (pinned entries), emoji,
GIF, kaomoji and symbols tabs. The GIF tab searches public GIF sites: the
sources are URL templates in `~/.config/clip/gif-sources.conf`, one per line,
with `%s` where the query goes (defaults: the Giphy and Tenor search pages).
The `...` button next to the search shows the sources and adds a new one, so a
site that changes or disappears can be replaced without rebuilding.
