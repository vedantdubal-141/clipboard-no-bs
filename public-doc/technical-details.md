# Technical Details

## Architecture

Two independent C binaries communicate over a local Unix domain socket and a
content-addressed directory — no desktop environment, no D-Bus, no Qt/GTK:

```text
clipboard (Wayland / X11)
        │
        ▼
      clipboard-no-bs-daemon  (~162 KB)  ──►  ~/.local/share/clip/
                               ├── index.tsv          (0600, atomic rename)
                               ├── blobs/<sha256>     (0600, deduplicated)
                               └── clip.sock          (0600, Unix socket)
                                        ▲
                                        │ LIST / PIN / DELETE / CLEAR
                                        │
     clipboard-no-bs (~4.4 MB static Raven/Vulkan) ──► wl-copy / xclip
```

## Footprint & Dependencies

Measured from the static release build:

| Binary | Size | Shared libraries (`ldd`) |
|---|---|---|
| `clipboard-no-bs-daemon` | ~162 KB | `libwayland-client`, `libxcb`, `libxcb-xfixes`, `libm`, `libc` (+ transitive `libffi`) |
| `clipboard-no-bs` | ~4.4 MB | `libc`, `libm`, `libX11`, `libxcb` (+ transitive `libXau`/`libXdmcp`); Vulkan & Wayland loaded dynamically |

## Daemon (`clipboard-no-bs-daemon`)

- **Wayland backend (`src/backend-wayland.c`)**:
  - Prefers `ext-data-control-v1`, automatically falling back to
    `wlr-data-control-unstable-v1` (v2 when advertised, else v1) for older
    wlroots compositors.
  - Reads offers on short-lived worker threads tracked by `readers_lock` /
    `readers_cond` and drained cleanly on shutdown.
  - Tracks `sel_offer` and `pri_offer` separately so optional `PRIMARY`
    selection events never drop active `CLIPBOARD` offers.
- **X11 backend (`src/backend-x11.c`)**:
  - Raw XCB + XFIXES (`TARGETS`, `UTF8_STRING`, `image/png`, `INCR` chunked
    transfers). No `xclip`/`clipnotify` required for recording.
  - Dynamically selects/deselects XFIXES events on `PRIMARY` when
    `capture_primary` changes.
- **Single-instance & resilience**:
  - Probes an existing `clip.sock` before binding so a second `clipboard-no-bs-daemon` never
    steals or unlinks a live daemon's socket (inode-checked on unlink).
  - Treats `POLLERR`/`POLLHUP`/`POLLNVAL` and lost display connections as fatal
    so the daemon exits cleanly instead of busy-looping a CPU core.
  - Ignores `SIGPIPE`, binds `clip.sock` under `umask(0077)`, sets `SO_RCVTIMEO`
    and `SO_SNDTIMEO` (2 s).
- **Storage (`src/store.c`)**:
  - SHA-256 content-addressed blobs under `~/.local/share/clip/blobs/` (`0700`
    dirs, `0600` files).
  - Duplicates move to the front without rewriting the blob.
  - Caps: 1,000 entries, 512 MB total, 64 MB per entry; pinned entries are
    exempt from size/count pruning.
  - Atomic index writes (`index.tsv.tmp` with `ferror()` + `fclose()` checks
    before `rename()`).
  - Live-reloaded TTL expiry (`auto_clear_unpinned_hours` /
    `auto_clear_pinned_hours`) checked on startup, every 60 s, and before
    `LIST`.

## Control Socket Protocol

One command per connection on `$CLIP_DIR/clip.sock`:

| Command | Response |
|---|---|
| `LIST` | `hash\tmime\tsize\ttime\tpinned\n` per entry, newest first |
| `PIN <hash> <0\|1>` | `OK` or `ERR` |
| `DELETE <hash>` | `OK` or `ERR` |
| `CLEAR` | `OK` (removes unpinned entries only) |

## Picker (`clipboard-no-bs`)

Built with vendored Raven `0.3.1` (retained-mode C UI, Vulkan renderer,
frosted-glass and solid looks):

- **Window system detection**: chooses `wl-copy` vs `xclip` using
  `Rwindow_get_native_handle().system` (not `WAYLAND_DISPLAY`, which is also
  set under XWayland).
- **Non-blocking copy**: passes store blob paths directly to a child holder
  process (`spawn_holder_file`), never blocking the UI thread writing multi-MB
  payloads over a pipe.
- **Async media pipeline**: a 2-thread background worker pool runs `identify`
  and `magick`/`convert` off the UI thread. Image dimensions are persisted in
  `~/.cache/clip/dims.tsv` and 96 px thumbnails in `~/.cache/clip/thumbs/`.
  GPU textures are created on the UI thread inside `on_frame()` and destroyed
  via a deferred queue so Vulkan never reads freed textures.
- **Search**: case-insensitive substring match first, falling back to a
  gap-capped subsequence fuzzy match. Text entries > 4 KB fall back to a
  full-text blob scan (up to 1 MB). `Favorites` filters both pinned entries
  and saved chips/GIFs.
- **Config (`~/.config/clip/config.conf`)**: plain `key=value` shared by
  `clipboard-no-bs-daemon` and `clipboard-no-bs` (`ui_scale`, `font_scale`/`font_size`, `window_width`,
  `window_height`, `theme`, `max_rows`, `auto_paste`, `capture_primary`, `auto_start_daemon`,
  `auto_clear_unpinned_hours`, `auto_clear_pinned_hours`). Scale values clamp
  to `0.5 .. 2.5`; live zoom (`Ctrl+=` / `Ctrl+-` / `Ctrl+0`) and the Settings
  tab save atomically.
- **GIF tab**: spawns `curl` asynchronously via `posix_spawn`, extracts unique
  `.gif` URLs from configured URL templates in
  `~/.config/clip/gif-sources.conf` (`%s` placeholder), downloads asynchronously
  on click, and hands the file to `wl-copy`/`xclip`.

## Credits

Built with [Raven](https://github.com/oscar-soirey/Raven) (Oscar Soirey) **v0.3.1** — the exact version vendored in the release tarball and shipped as the `raven-0.3.1.tar.gz` release asset.
