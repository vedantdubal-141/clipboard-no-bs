# Installation Guide

Small C binaries with no desktop-environment dependency, working identically on
X11 and Wayland.

## Runtime Requirements

| Package | Purpose | Arch | Debian / Ubuntu | Fedora |
|---|---|---|---|---|
| `wl-clipboard` | Copy back on Wayland (`wl-copy`) | `wl-clipboard` | `wl-clipboard` | `wl-clipboard` |
| `xclip` | Copy back on X11 (`xclip`) | `xclip` | `xclip` | `xclip` |
| `imagemagick` | Image thumbnails & dimensions | `imagemagick` | `imagemagick` | `ImageMagick` |
| `curl` | GIF tab search & download | `curl` | `curl` | `curl` |
| Vulkan loader | Required by Raven UI (`clip-ui`) | `vulkan-icd-loader` | `libvulkan1` | `vulkan-loader` |
| `wtype` *(optional)* | Auto-paste on Wayland (`auto_paste=1`) | `wtype` | `wtype` | `wtype` |
| `xdotool` *(optional)* | Auto-paste on X11 (`auto_paste=1`) | `xdotool` | `xdotool` | `xdotool` |

### Vulkan GPU Driver (Important for `clip-ui`)

`clipd` has no GPU dependency, but `clip-ui` renders with Vulkan (no OpenGL
or Cairo backend). Install the driver matching your GPU:

```sh
# Intel
sudo pacman -S mesa vulkan-icd-loader vulkan-intel

# AMD
sudo pacman -S mesa vulkan-icd-loader vulkan-radeon

# NVIDIA
sudo pacman -S nvidia-utils vulkan-icd-loader

# Very old CPUs/iGPUs or VMs without hardware Vulkan (software lavapipe)
sudo pacman -S vulkan-swrast
```

*(On software Vulkan, set `theme=dark` in `~/.config/clip/config.conf` to skip
frosted-glass blur shaders and keep CPU usage low.)*

## Option 1: Automated Installer (`~/.local/bin`)

```sh
./install.sh
```

Works on Arch, Debian/Ubuntu, Fedora, and openSUSE. It installs dependencies,
builds `clipd` and the portable static `clip-ui`, copies them to
`~/.local/bin/`, and optionally wires autostart + `Mod+V` for niri, Hyprland,
mango, sway, i3, awesome, openbox, and bspwm.

Skip dependency checks or WM config edits if you prefer:

```sh
./install.sh --no-deps --no-config
```

## Option 2: Manual Build & Install (`PREFIX` / `DESTDIR`)

Build dependencies: `gcc`/`cc`, `make`, `pkg-config`, `wayland`,
`wayland-protocols`, `libxcb`, `xcb-xfixes` (bundled in `libxcb` on Arch),
`libx11`, `wayland-scanner`. The Raven SDK is **not** vendored in this
repository: put a static SDK build in `raven-sdk/gnu-static/` first, e.g.
with the Raven SDK installer (`--sdk-dir raven-sdk --targets auto`), or build
Raven from source and install it there.

```sh
make
make -C ui RAVEN_STATIC=1

# Install to /usr/local/bin (override with PREFIX=/usr or DESTDIR=/pkgdir)
sudo make install
sudo make -C ui RAVEN_STATIC=1 install
```

For packaging (e.g. a `PKGBUILD`):

```sh
make PREFIX=/usr DESTDIR="$pkgdir" install
make -C ui RAVEN_STATIC=1 PREFIX=/usr DESTDIR="$pkgdir" install
```

## Autostart & Keybind

Start `clipd` once per graphical session and bind `clip-ui` to a shortcut:

- **niri (`~/.config/niri/config.kdl`)**:
  ```kdl
  spawn-at-startup "clipd"
  binds {
      Mod+V { spawn "clip-ui"; }
  }
  ```
- **Hyprland (`hyprland.conf`)**:
  ```ini
  exec-once = clipd
  bind = SUPER, V, exec, clip-ui
  ```
- **sway / i3**:
  ```ini
  exec clipd
  bindsym $mod+v exec clip-ui
  ```
- **systemd user service** (optional, installed by `make install`):
  ```sh
  systemctl --user enable --now clipd.service
  ```
