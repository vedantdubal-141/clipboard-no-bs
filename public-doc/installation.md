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
| Vulkan loader | Required by Raven UI (`clipboard-no-bs`) | `vulkan-icd-loader` | `libvulkan1` | `vulkan-loader` |
| `wtype` *(optional)* | Auto-paste on Wayland (`auto_paste=1`) | `wtype` | `wtype` | `wtype` |
| `xdotool` *(optional)* | Auto-paste on X11 (`auto_paste=1`) | `xdotool` | `xdotool` | `xdotool` |

### Vulkan GPU Driver (Important for `clipboard-no-bs`)

`clipboard-no-bs-daemon` has no GPU dependency, but `clipboard-no-bs` renders with Vulkan (no OpenGL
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
builds `clipboard-no-bs-daemon` and the portable static `clipboard-no-bs`, copies them to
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

Start `clipboard-no-bs-daemon` once per graphical session and bind `clipboard-no-bs` to a shortcut:

- **niri (`~/.config/niri/config.kdl`)**:
  ```kdl
  spawn-at-startup "clipboard-no-bs-daemon"
  binds {
      Mod+V { spawn "clipboard-no-bs"; }
  }
  ```
- **Hyprland (`hyprland.conf`)**:
  ```ini
  exec-once = clipboard-no-bs-daemon
  bind = SUPER, V, exec, clipboard-no-bs
  ```
- **sway / i3**:
  ```ini
  exec clipboard-no-bs-daemon
  bindsym $mod+v exec clipboard-no-bs
  ```
- **systemd user service** (optional, installed by `make install`):
  ```sh
  systemctl --user enable --now clipboard-no-bs.service
  ```
