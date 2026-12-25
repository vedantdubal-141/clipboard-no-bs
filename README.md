# clipboard-no-bs

[![Release](https://img.shields.io/github/v/release/vedantdubal-141/clipboard-no-bs?label=release)](https://github.com/vedantdubal-141/clipboard-no-bs/releases/latest)
[![License](https://img.shields.io/badge/license-AGPL--3.0--or--later%20%7C%20McRae-blue)](LICENSE)
[![Platform](https://img.shields.io/badge/platform-X11%20%2B%20Wayland-green)](#requirements-wayland-and-x11)
[![DE](https://img.shields.io/badge/DE-agnostic-purple)](#why-is-it-here-)

> justclip — "just works, no DE drama."

### what is it ?

A clipboard manager with the super minimal philosophy 
small C programs, no desktop-environment dependency, the same behaviour on
X11 and Wayland, and a picker that looks good without a 500 MB framework.


## why is it here ?
In my half decade of using linux, and my dad's 20 year of using linux, i never seen complete complete clipboard manager..
KDE has one (`Klipper`) but it's DE dependent, same with Gnome (`gnome-clipboard-daemon` and `gpaste`), the same with xfce (`xfce4-clipman`)... there are others like (`copyq`) but they are heavy, for Gnome wayland it needs shell extenions, there is `Copyous,Pano,Clipboard History`, they are gnome dependent , some are unmaintained and lack modern features..

Now there are good ones like ` cliphist` BUT It's wayland only..

I need a clipboard manager that works on both X11 and Wayland.. and it should be lightweight.. and it should have a picker that looks good without a 500 MB framework. (Cough cough `Quickshell V4`)

And it should have features like:

- Images support
- GIF support
- Emojis support
- Auto paste after copying via wtype/xdotool
- Has emotications OwO
- looks decent
- Truely DE agnostic (Niri( wayland / Smithay ),Awesome(x11) , bspwm(x11), Hyprland (Aquamarine), kDE(wayland/x11),xfce(x11, experimental wayland), mate(x11), cinneman(x11,experimental wayland)) Etc, as someone who switchs DE a lot , tries new and experimental things i don't want my basic necessity to break   


## Screenshots

| Clipboard | Favorites | Emoji |
| :---: | :---: | :---: |
| ![Clipboard](public-doc/images/01-clipboard.png) | ![Favorites](public-doc/images/02-favorites.png) | ![Emoji](public-doc/images/03-emoji.png) |

| Kaomoji | Symbols | Settings |
| :---: | :---: | :---: |
| ![Kaomoji](public-doc/images/04-kaomoji.png) | ![Symbols](public-doc/images/05-symbols.png) | ![Settings](public-doc/images/06-settings.png) |

## Credits

The picker (`clipboard-no-bs`) is built with [Raven](https://github.com/oscar-soirey/Raven)
by Oscar Soirey — a lightweight, multithreaded GUI library in C.
This release was built and tested against **Raven v0.3.1** (the vendored
static SDK in the release tarball, and the `raven-0.3.1.tar.gz` release
asset are both that exact version). Huge thanks to Oscar for making a
proper C toolkit that works on X11 and Wayland without dragging in a
whole framework — clipboard-no-bs wouldn't exist without it.

License note: Raven itself is Apache-2.0; clipboard-no-bs is dual-licensed
AGPL-3.0-or-later / McRae (packages ship as AGPL-3.0-or-later), and links
Raven statically. See `LICENSE`.

## Quick Install

- **Arch Linux (`.pkg.tar.zst`):** download from [Releases](https://github.com/vedantdubal-141/clipboard-no-bs/releases/latest) and run `sudo pacman -U ./clipboard-no-bs-0.0.1-1-x86_64.pkg.tar.zst`
- **Debian / Ubuntu / Mint / Zorin (`.deb`):** download from [Releases](https://github.com/vedantdubal-141/clipboard-no-bs/releases/latest) and run `sudo apt install ./clipboard-no-bs_0.0.1_amd64.deb`
- **Nix / NixOS:** `nix run github:vedantdubal-141/clipboard-no-bs`
- **From source:** `git clone https://github.com/vedantdubal-141/clipboard-no-bs && cd clipboard-no-bs && ./install.sh`

See [Installation Guide](public-doc/installation.md) for Vulkan driver notes and WM keybinds.

## Docs

- [Installation Guide](public-doc/installation.md)
- [Uninstallation Guide](public-doc/uninstallation.md)
- [Technical Details](public-doc/technical-details.md)
- [Release Roadmap / TODO](doc/TODO.md)
- [License](LICENSE) — Dual-licensed: **`AGPL-3.0-or-later`** ([full text](LICENSE-AGPL-3.0)) OR **`McRae General Public License v4.r53`** ([full text](LICENSE-MCRAE)); packages ship under `AGPL-3.0-or-later`.

## Configuration Options 
``~/.config/clip/config.conf``


```ini
ui_scale=1.0                  # overall UI scale on top of monitor scale (0.5 .. 2.5); also Ctrl+= / Ctrl+- / Ctrl+0
font_scale=1.0                # text scale multiplier (0.5 .. 2.5; font_size=PX also accepted as PX/13)
window_width=760              # logical width before ui_scale (480 .. 1920)
window_height=620             # logical height before ui_scale (360 .. 1440)
theme=glass-dark              # glass-dark, glass-light, dark, light, high-contrast-dark, high-contrast-light
max_rows=60                   # max clipboard rows shown (10 .. 500)
auto_paste=0                  # paste after copying via wtype/xdotool (0 = off, 1 = on)
capture_primary=0             # capture PRIMARY middle-click selection in clipboard-no-bs-daemon (0 = off, 1 = on; live-reloaded)
auto_start_daemon=1           # start clipboard-no-bs-daemon automatically if not running (0 = off, 1 = on)
auto_clear_unpinned_hours=0   # TTL in hours for unpinned entries (0 = never expire, 0 .. 87600; live-reloaded)
auto_clear_pinned_hours=0     # TTL in hours for pinned entries (0 = never expire, 0 .. 87600; live-reloaded)
```

*(Note: `font_size=PX` is accepted on load as a shorthand for `font_scale = PX / 13.0`, and `CLIP_UI_THEME` env var overrides `theme` when set. Other config files: `~/.config/clip/gif-sources.conf` for GIF search URL templates.)*


`~/.config/clip/gif-sources.conf`
```ini
# A plain text file with one URL template per line.
# Use %s as the placeholder for the search term.
https://giphy.com/search/%s
https://tenor.com/search/%s-gifs
```

*(You can add, remove, or reorder sources directly from the GIF tab `...` menu or the Settings tab.)*

### Requirements (Wayland and X11)

Runtime dependencies:
- **Wayland copy back**: `wl-clipboard` (`wl-copy`)
- **X11 copy back**: `xclip`
- **Image thumbnails & dimensions**: `imagemagick`
- **GIF tab search & download**: `curl`
- **Vulkan loader + GPU driver**: `vulkan-icd-loader` + driver (see below)
- **Optional auto-paste** (`auto_paste=1`): `wtype` (Wayland), `xdotool` (X11)

Arch example:
```sh
sudo pacman -S wl-clipboard xclip imagemagick curl vulkan-icd-loader
# Optional for auto_paste=1:
sudo pacman -S wtype xdotool
```

## IMP NOTE 

### GNOME Wayland caveat

GNOME's compositor (Mutter) intentionally does **not** implement
`ext-data-control-v1` or `wlr-data-control-unstable-v1`, blocking unfocused
background clients from reading the clipboard. Because of that, the background
daemon cannot record clipboard history on **GNOME Wayland** without a GNOME
Shell extension bridging Mutter's internal `Meta.Selection` API (the picker
itself still opens while focused, and **GNOME on X11** works normally).

### Vulkan requirement

You only need Vulkan (no tiny CPU fallback ): on machines without a working Vulkan driver/ICD, clipboard-no-bs won't open (unlike a Cairo/software toolkit).(*** There is workaround, see below ***)


for intel
`sudo pacman -S mesa vulkan-icd-loader vulkan-intel`

for amd
`sudo pacman -S mesa vulkan-icd-loader vulkan-radeon`

for nvidia
`sudo pacman -S nvidia-utils vulkan-icd-loader`

Older than that (e.g. Intel Core 2 Duo, Sandy/Ivy Bridge with no proper Vulkan, old laptops, or VMs without GPU passthrough): no hardware Vulkan driver exists.


 ***Workaround***: `lavapipe` (Mesa software Vulkan)
   - Package on Arch: **`vulkan-swrast`** (Debian/Ubuntu: `mesa-vulkan-drivers`, Fedora: `mesa-vulkan-drivers`).
   - It implements Vulkan on the CPU via LLVMpipe/lavapipe, so `clipboard-no-bs` **will** open even on old hardware or a basic VM.
   - **Tradeoff:** it's much heavier than Cairo/X11 software drawing — the frosted-glass blur/refraction shaders (`R_THEME_GLASS_DARK`) run on the CPU, so it uses noticeable CPU and feels sluggish on very old CPUs (switching `theme=dark` in `~/.config/clip/config.conf` helps a lot because solid surfaces skip the glass blur!).
   