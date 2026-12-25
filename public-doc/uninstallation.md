# Uninstallation Guide

## 1. Stop the Daemon

```sh
pkill -f clipboard-no-bs-daemon || true
# If using the systemd user service:
systemctl --user disable --now clipboard-no-bs.service 2>/dev/null || true
```

## 2. Remove the Binaries

### If installed via `./install.sh` (default `~/.local/bin`)

```sh
rm -f ~/.local/bin/clipboard-no-bs-daemon ~/.local/bin/clipboard-no-bs
```

### If installed via `make install`

Use the same `PREFIX` you installed with (default `/usr/local`):

```sh
sudo make uninstall
sudo make -C ui uninstall

# Or if installed with PREFIX=/usr:
sudo make PREFIX=/usr uninstall
sudo make -C ui PREFIX=/usr uninstall
```

## 3. Remove Window Manager Autostart / Keybind

Remove the `clipboard-no-bs-daemon` / `clipboard-no-bs` lines you added to your WM config (for example
`~/.config/niri/config.d/95-clip.kdl`, `hyprland.conf`, `sway/config`,
`i3/config`, `bspwmrc`, `awesome/rc.lua`, `openbox/rc.xml`, or
`mango/config.conf`).

## 4. Remove User Data, Config, and Cache *(optional)*

Only run this if you also want to delete saved clipboard history, favorites,
settings, and cached thumbnails:

```sh
rm -rf ~/.local/share/clip   # history index, blobs, favorites.tsv, clip.sock
rm -rf ~/.config/clip        # config.conf, gif-sources.conf
rm -rf ~/.cache/clip         # thumbnails and cached image dimensions (dims.tsv)
```
