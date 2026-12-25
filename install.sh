#!/usr/bin/env bash
# clipboard-no-bs installer - builds clipboard-no-bs-daemon + clipboard-no-bs, installs them and wires the keybind
# and the daemon autostart into the window managers found on this machine.
#
#   ./install.sh                  interactive
#   ./install.sh -y               accept the defaults
#   ./install.sh --no-deps        skip the dependency step
#   ./install.sh --no-config      build and install only
#   ./install.sh --wms niri,i3    wire only these
#   ./install.sh --bin-dir ~/bin  where the binaries go
#
# Wired automatically: niri, hyprland, mango, sway, i3, awesome, openbox,
# bspwm. For anything else the keybind to add is printed at the end.
#
# Distros: Arch, Debian/Ubuntu, Fedora, openSUSE (package names differ,
# the script detects /etc/os-release).
set -euo pipefail

SRC_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
BIN_DIR="${BIN_DIR:-$HOME/.local/bin}"
ASSUME_YES=0
DO_DEPS=1
DO_CONFIG=1
WM_CHOICE=""

while [ $# -gt 0 ]; do
    case "$1" in
        -y|--yes) ASSUME_YES=1 ;;
        --no-deps) DO_DEPS=0 ;;
        --no-config) DO_CONFIG=0 ;;
        --wms) shift; WM_CHOICE="${1:-}" ;;
        --bin-dir) shift; BIN_DIR="${1:-}"; [ -n "$BIN_DIR" ] || { echo "--bin-dir needs a path" >&2; exit 1; } ;;
        -h|--help) sed -n '2,/^set -euo/p' "${BASH_SOURCE[0]}" | sed '$d' | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown option: $1 (try --help)" >&2; exit 1 ;;
    esac
    shift
done

if [ -t 1 ]; then
    C_OK=$'\033[32m'; C_WARN=$'\033[33m'; C_ERR=$'\033[31m'
    C_HDR=$'\033[1;36m'; C_OFF=$'\033[0m'
else
    C_OK=""; C_WARN=""; C_ERR=""; C_HDR=""; C_OFF=""
fi
hdr() { printf '\n%s==> %s%s\n' "$C_HDR" "$*" "$C_OFF"; }
ok() { printf '%s   ok%s  %s\n' "$C_OK" "$C_OFF" "$*"; }
warn() { printf '%swarn%s  %s\n' "$C_WARN" "$C_OFF" "$*"; }
die() { printf '%serr%s   %s\n' "$C_ERR" "$C_OFF" "$*" >&2; exit 1; }
ask() {
    [ "$ASSUME_YES" -eq 1 ] && return 1
    [ -t 0 ] || return 1
    printf '  %s ' "$1"
    read -r _ans
    return 0
}

# ── distro ────────────────────────────────────────────────────────────────
DISTRO=unknown
if [ -r /etc/os-release ]; then
    # shellcheck disable=SC1091
    . /etc/os-release
fi
_ids="${ID:-} ${ID_LIKE:-}"
case " $_ids " in
    *arch*) DISTRO=arch ;;
    *debian*|*ubuntu*) DISTRO=debian ;;
    *fedora*|*rhel*) DISTRO=fedora ;;
    *suse*) DISTRO=suse ;;
esac

case "$DISTRO" in
    arch)
        BUILD_PKGS=(gcc make pkgconf wayland wayland-protocols libxcb libx11)
        RUN_PKGS=(wl-clipboard xclip imagemagick curl vulkan-icd-loader libx11)
        ;;
    debian)
        BUILD_PKGS=(build-essential pkg-config libwayland-dev libwayland-bin wayland-protocols libxcb1-dev libxcb-xfixes0-dev libx11-dev)
        RUN_PKGS=(wl-clipboard xclip imagemagick curl libvulkan1 libx11-6)
        ;;
    fedora)
        BUILD_PKGS=(gcc make pkgconf-pkg-config wayland-devel wayland-protocols-devel libxcb-devel xcb-util-devel libX11-devel)
        RUN_PKGS=(wl-clipboard xclip ImageMagick curl vulkan-loader libX11)
        ;;
    suse)
        BUILD_PKGS=(gcc make pkg-config wayland-devel wayland-protocols-devel libxcb-devel xcb-util-devel libX11-devel)
        RUN_PKGS=(wl-clipboard xclip ImageMagick curl vulkan-loader libX11-6)
        ;;
    *)
        BUILD_PKGS=(gcc make pkg-config)
        RUN_PKGS=(wl-clipboard xclip imagemagick curl)
        warn "unknown distro: install the build tools and the X11/Wayland headers yourself"
        ;;
esac

pkg_present() {
    case "$DISTRO" in
        arch) pacman -Q "$1" >/dev/null 2>&1 ;;
        debian) dpkg -s "$1" >/dev/null 2>&1 ;;
        *) rpm -q "$1" >/dev/null 2>&1 ;;
    esac
}

install_pkgs() {
    case "$DISTRO" in
        arch) sudo pacman -S --needed --noconfirm "$@" ;;
        debian) sudo apt-get install -y "$@" ;;
        fedora) sudo dnf install -y "$@" ;;
        suse) sudo zypper install -y "$@" ;;
        *) return 1 ;;
    esac
}

# ── 1/5 dependencies ─────────────────────────────────────────────────────
if [ "$DO_DEPS" -eq 1 ]; then
    hdr "1/5  dependencies"
    missing=()
    for p in "${BUILD_PKGS[@]}" "${RUN_PKGS[@]}"; do
        pkg_present "$p" || missing+=("$p")
    done
    tools_ok=1
    for t in cc make pkg-config wayland-scanner; do
        command -v "$t" >/dev/null 2>&1 || tools_ok=0
    done
    if pkg-config --exists wayland-client xcb xcb-xfixes x11 2>/dev/null; then hdrs_ok=1; else hdrs_ok=0; fi
    if [ "${#missing[@]}" -eq 0 ] && [ "$tools_ok" -eq 1 ] && [ "$hdrs_ok" -eq 1 ]; then
        ok "everything is installed"
    else
        [ "$tools_ok" -eq 0 ] && warn "missing a tool: cc, make, pkg-config or wayland-scanner"
        [ "$hdrs_ok" -eq 0 ] && warn "missing a header: wayland-client, xcb, xcb-xfixes or x11"
        if [ "${#missing[@]}" -gt 0 ]; then
            echo "  missing packages: ${missing[*]}"
            do_it=0
            if [ "$ASSUME_YES" -eq 1 ]; then
                do_it=1
            elif ask "Install them now with the system package manager? [Y/n]"; then
                case "${_ans:-y}" in [yY]*) do_it=1 ;; esac
            fi
            if [ "$do_it" -eq 1 ]; then
                install_pkgs "${missing[@]}" || die "package installation failed"
            else
                warn "skipped - the build will fail until they are installed"
            fi
        fi
    fi
    if ldconfig -p 2>/dev/null | grep -q 'libvulkan\.so\.1'; then
        ok "Vulkan loader present (the GPU driver is your system's own)"
    else
        warn "no Vulkan loader found: install one (vulkan-icd-loader / libvulkan1 / vulkan-loader) and a GPU driver"
    fi
else
    hdr "1/5  dependencies: skipped (--no-deps)"
fi

# ── 2/5 Raven SDK ────────────────────────────────────────────────────────
hdr "2/5  Raven SDK"
if [ -d "$SRC_DIR/raven-sdk/gnu-static" ] || [ -d "$SRC_DIR/raven-sdk/gnu-shared" ]; then
    ok "$SRC_DIR/raven-sdk"
else
    die "Raven SDK not found in $SRC_DIR/raven-sdk - download the Raven SDK installer (or build Raven from source) and install the static package there, e.g. ./RavenSDKInstaller --cli --sdk-dir raven-sdk --no-designer --targets auto --yes"
fi

# ── 3/5 build ───────────────────────────────────────────────────────────
hdr "3/5  build"
JOBS="$(nproc 2>/dev/null || echo 4)"
make -C "$SRC_DIR" -j"$JOBS"
if [ -d "$SRC_DIR/raven-sdk/gnu-static" ]; then
    make -C "$SRC_DIR/ui" RAVEN_STATIC=1
    UI_BIN="$SRC_DIR/ui/clipboard-no-bs-static"
else
    make -C "$SRC_DIR/ui"
    UI_BIN="$SRC_DIR/ui/clipboard-no-bs"
    warn "no static Raven build: clipboard-no-bs will need raven-sdk at its build path"
fi
ok "built clipboard-no-bs-daemon and clipboard-no-bs"

# ── 4/5 install ─────────────────────────────────────────────────────────
hdr "4/5  install"
mkdir -p "$BIN_DIR"
install -m 755 "$SRC_DIR/build/clipboard-no-bs-daemon" "$BIN_DIR/clipboard-no-bs-daemon"
install -m 755 "$UI_BIN" "$BIN_DIR/clipboard-no-bs"
ok "$BIN_DIR/clipboard-no-bs-daemon"
ok "$BIN_DIR/clipboard-no-bs"
case ":$PATH:" in
    *":$BIN_DIR:"*) ok "$BIN_DIR is in PATH" ;;
    *) warn "$BIN_DIR is not in PATH: add it, or use $BIN_DIR/clipboard-no-bs" ;;
esac
if [ "${XDG_SESSION_TYPE:-}" = "wayland" ] || [ -n "${WAYLAND_DISPLAY:-}" ]; then
    ok "Wayland session: clipboard-no-bs-daemon uses ext-data-control-v1"
else
    ok "X11 session: clipboard-no-bs-daemon uses XFIXES"
fi

# ── helpers for config edits ────────────────────────────────────────────
replace_block() { # file start end ; block on stdin
    local file="$1" start="$2" end="$3" tmp
    tmp="$(mktemp)"
    [ -f "$file" ] || : > "$file"
    awk -v s="$start" -v e="$end" '
        $0 == s { skip = 1; next }
        $0 == e { skip = 0; next }
        !skip { print }
    ' "$file" > "$tmp"
    cat >> "$tmp"
    mv "$tmp" "$file"
}
ensure_line() { # file line
    grep -qxF "$2" "$1" 2>/dev/null || printf '%s\n' "$2" >> "$1"
}

# ── 5/5 window managers ────────────────────────────────────────────────
wm_path() {
    case "$1" in
        niri) [ -d "$HOME/.config/niri" ] && echo "$HOME/.config/niri/config.kdl" ;;
        hyprland)
            if [ -f "$HOME/.config/hypr/hyprland.lua" ]; then echo "$HOME/.config/hypr/hyprland.lua"
            elif [ -f "$HOME/.config/hypr/hyprland.conf" ]; then echo "$HOME/.config/hypr/hyprland.conf"; fi ;;
        mango) [ -f "$HOME/.config/mango/config.conf" ] && echo "$HOME/.config/mango/config.conf" ;;
        sway) [ -f "$HOME/.config/sway/config" ] && echo "$HOME/.config/sway/config" ;;
        i3) [ -f "$HOME/.config/i3/config" ] && echo "$HOME/.config/i3/config" ;;
        awesome) [ -d "$HOME/.config/awesome" ] && echo "$HOME/.config/awesome/rc.lua" ;;
        openbox) [ -f "$HOME/.config/openbox/rc.xml" ] && echo "$HOME/.config/openbox/rc.xml" ;;
        bspwm) [ -f "$HOME/.config/bspwm/bspwmrc" ] && echo "$HOME/.config/bspwm/bspwmrc" ;;
    esac
}
WM_NAMES=(niri hyprland mango sway i3 awesome openbox bspwm)

wire_niri() {
    local dir="$HOME/.config/niri" frag key="Mod+V"
    if grep -rqE 'Mod\+V([^A-Za-z]|$)' "$dir" --include='*.kdl' --exclude='95-clip.kdl' 2>/dev/null; then
        key="Mod+Alt+V"
    fi
    if [ -d "$dir/config.d" ]; then
        frag="$dir/config.d/95-clip.kdl"
        mkdir -p "$dir/config.d"
        cat > "$frag" <<EOF
// >>> clip >>>
// managed by install.sh
spawn-at-startup "$BIN_DIR/clipboard-no-bs-daemon"
binds {
    $key { spawn "$BIN_DIR/clipboard-no-bs"; }
}
// <<< clip <<<
EOF
    else
        frag="$dir/config.kdl"
        [ -f "$frag" ] || : > "$frag"
        sed -i '/clip-bind$/d' "$frag" 2>/dev/null || true
        replace_block "$frag" "// >>> clip >>>" "// <<< clip <<<" <<EOF
// >>> clip >>>
// managed by install.sh
spawn-at-startup "$BIN_DIR/clipboard-no-bs-daemon"
// <<< clip <<<
EOF
        local tmp; tmp="$(mktemp)"
        awk -v ins="    $key { spawn \"$BIN_DIR/clipboard-no-bs\"; } // clip-bind" '
            /^[[:space:]]*binds[[:space:]]*\{/ { inb = 1 }
            { print }
            inb {
                n = gsub(/\{/, "{"); m = gsub(/\}/, "}")
                depth += n - m
                if (depth == 0 && !done) { print ins; done = 1; inb = 0 }
            }
        ' "$frag" > "$tmp"
        mv "$tmp" "$frag"
    fi
    ok "niri: $key opens the picker, clipboard-no-bs-daemon at startup ($frag)"
    if command -v niri >/dev/null 2>&1; then
        niri validate -c "$HOME/.config/niri/config.kdl" >/dev/null 2>&1 \
            && ok "niri config validates" || warn "niri config validation failed"
    fi
}

wire_hyprland() {
    local f; f="$(wm_path hyprland)"
    [ -n "$f" ] || return 0
    if [[ "$f" == *.lua ]]; then
        replace_block "$f" "-- >>> clip >>>" "-- <<< clip <<<" <<EOF
-- >>> clip >>>
-- managed by install.sh
hl.bind("SUPER + V", hl.dsp.exec_cmd("$BIN_DIR/clipboard-no-bs"))
hl.on("hyprland.start", function() hl.exec_cmd("$BIN_DIR/clipboard-no-bs-daemon") end)
-- <<< clip <<<
EOF
    else
        replace_block "$f" "# >>> clip >>>" "# <<< clip <<<" <<EOF
# >>> clip >>>
# managed by install.sh
bind = SUPER, V, exec, $BIN_DIR/clipboard-no-bs
exec-once = $BIN_DIR/clipboard-no-bs-daemon
# <<< clip <<<
EOF
    fi
    if awk '/>>> clip >>>/{s=1;next} /<<< clip <<</{s=0;next} !s' "$f" | grep -qiE 'SUPER[^,]*,[[:space:]]*V[[:space:],]|SUPER[^"]*\+[[:space:]]*V"'; then
        warn "hyprland: another SUPER+V bind exists outside the clip block - the last one wins"
    fi
    ok "hyprland: SUPER+V opens the picker, clipboard-no-bs-daemon at startup ($f)"
}

wire_mango() {
    local f; f="$(wm_path mango)"
    [ -n "$f" ] || return 0
    sed -i '/# >>> clip >>>/,/# <<< clip <<</d' "$f" 2>/dev/null || true
    sed -i -E 's|^([[:space:]]*bind=SUPER,v,.*)|# (clip) \1|' "$f"
    cat >> "$f" <<EOF

# >>> clip >>>
bind=SUPER,v,spawn,$BIN_DIR/clipboard-no-bs
exec_once=$BIN_DIR/clipboard-no-bs-daemon
# <<< clip <<<
EOF
    ok "mango: SUPER+V opens the picker, clipboard-no-bs-daemon at startup ($f)"
    if command -v mango >/dev/null 2>&1; then
        mango -p -c "$f" >/dev/null 2>&1 && ok "mango config validates" || warn "mango config validation failed"
    fi
}

wire_sway() {
    local f; f="$(wm_path sway)"
    [ -n "$f" ] || return 0
    replace_block "$f" "# >>> clip >>>" "# <<< clip <<<" <<EOF
# >>> clip >>>
# managed by install.sh
exec $BIN_DIR/clipboard-no-bs-daemon
bindsym \$mod+v exec $BIN_DIR/clipboard-no-bs
# <<< clip <<<
EOF
    ok "sway: \$mod+v opens the picker, clipboard-no-bs-daemon at startup ($f)"
    if command -v sway >/dev/null 2>&1; then
        sway -C -c "$f" >/dev/null 2>&1 && ok "sway config validates" || warn "sway config validation failed"
    fi
}

wire_i3() {
    local f; f="$(wm_path i3)"
    [ -n "$f" ] || return 0
    replace_block "$f" "# >>> clip >>>" "# <<< clip <<<" <<EOF
# >>> clip >>>
# managed by install.sh
exec --no-startup-id $BIN_DIR/clipboard-no-bs-daemon
bindsym \$mod+v exec $BIN_DIR/clipboard-no-bs
# <<< clip <<<
EOF
    ok "i3: \$mod+v opens the picker, clipboard-no-bs-daemon at startup ($f)"
    if command -v i3 >/dev/null 2>&1; then
        i3 -C -c "$f" >/dev/null 2>&1 && ok "i3 config validates" || warn "i3 config validation failed"
    fi
}

wire_awesome() {
    local d="$HOME/.config/awesome" f="$HOME/.config/awesome/rc.lua"
    [ -f "$f" ] || { warn "awesome: no rc.lua"; return 0; }
    replace_block "$f" "-- >>> clip >>>" "-- <<< clip <<<" <<EOF
-- >>> clip >>>
-- managed by install.sh
root.keys(gears.table.join(root.keys(),
    awful.key({ "Mod4" }, "v", function()
        awful.spawn("$BIN_DIR/clipboard-no-bs")
    end)))
awful.spawn.once("$BIN_DIR/clipboard-no-bs-daemon")
-- <<< clip <<<
EOF
    ok "awesome: Mod4+V opens the picker, clipboard-no-bs-daemon at startup ($f)"
    if command -v awesome >/dev/null 2>&1; then
        awesome --check "$f" >/dev/null 2>&1 && ok "awesome config validates" || warn "awesome config validation failed"
    fi
}

wire_openbox() {
    local f; f="$(wm_path openbox)"
    [ -n "$f" ] || return 0
    local tmp; tmp="$(mktemp)"
    awk '
        /<!-- >>> clip >>> -->/ { skip = 1; next }
        /<!-- <<< clip <<< -->/ { skip = 0; next }
        !skip { print }
    ' "$f" > "$tmp"
    awk -v ins="  <!-- >>> clip >>> -->
  <keybind key=\"W-v\">
    <action name=\"Execute\">
      <command>$BIN_DIR/clipboard-no-bs</command>
    </action>
  </keybind>
  <!-- <<< clip <<< -->" '
        /<\/keyboard>/ && !done { print ins; done = 1 }
        { print }
    ' "$tmp" > "$f.new" && mv "$f.new" "$f"
    rm -f "$tmp"
    local auto="$HOME/.config/openbox/autostart"
    [ -f "$auto" ] || : > "$auto"
    ensure_line "$auto" "$BIN_DIR/clipboard-no-bs-daemon &"
    ok "openbox: W-v opens the picker (rc.xml), clipboard-no-bs-daemon at startup"
    if command -v xmllint >/dev/null 2>&1; then
        xmllint --noout "$f" 2>/dev/null && ok "rc.xml is valid XML" || warn "rc.xml is not valid XML"
    fi
}

wire_bspwm() {
    local f="$HOME/.config/bspwm/bspwmrc"
    local k="$HOME/.config/sxhkd/sxhkdrc"
    if [ -f "$k" ]; then
        replace_block "$k" "# >>> clip >>>" "# <<< clip <<<" <<EOF
# >>> clip >>>
# managed by install.sh
super + v
    $BIN_DIR/clipboard-no-bs
# <<< clip <<<
EOF
        ok "bspwm: super+v opens the picker (sxhkdrc)"
    else
        warn "bspwm: no sxhkdrc - bind $BIN_DIR/clipboard-no-bs yourself"
    fi
    ensure_line "$f" "pgrep -f clipboard-no-bs-daemon >/dev/null || $BIN_DIR/clipboard-no-bs-daemon &"
    ok "bspwm: clipboard-no-bs-daemon at startup (bspwmrc)"
}

manual_snippet() {
    cat <<EOF
  Any other window manager / desktop:
    1) bind a key to:  $BIN_DIR/clipboard-no-bs
    2) run at login:   $BIN_DIR/clipboard-no-bs-daemon

  The picker is a plain fixed-size borderless window, so any WM shows it,
  floating. On Wayland the compositor must expose data-control (niri,
  Hyprland, Sway, River, wlroots do; GNOME needs an extension for the daemon).

  Examples:
    river:    riverctl map normal Super V spawn "$BIN_DIR/clipboard-no-bs"
              riverctl spawn "$BIN_DIR/clipboard-no-bs-daemon"
    dwm:      { MODKEY, XK_v, spawn, { .v = (const char *[]){ "$BIN_DIR/clipboard-no-bs", NULL } } },
              autostart: "$BIN_DIR/clipboard-no-bs-daemon &"
    qtile:    Key([mod], "v", lazy.spawn("$BIN_DIR/clipboard-no-bs")),
    xmonad:   ((modm, xK_v), spawn "$BIN_DIR/clipboard-no-bs")
    leftwm:   [[keybind]] command = "Execute" value = "$BIN_DIR/clipboard-no-bs"
    KDE:      bind in System Settings -> Shortcuts, autostart clipboard-no-bs-daemon
    GNOME:    bind in Settings -> Keyboard, autostart clipboard-no-bs-daemon
              (the daemon needs a data-control extension there)
EOF
}

if [ "$DO_CONFIG" -eq 1 ]; then
    hdr "5/5  window managers"
    detected=()
    for w in "${WM_NAMES[@]}"; do [ -n "$(wm_path "$w")" ] && detected+=("$w"); done
    if [ "${#detected[@]}" -eq 0 ]; then
        warn "no supported WM config detected"
        manual_snippet
    else
        echo "  Detected on this machine:"
        i=1
        for w in "${detected[@]}"; do
            printf '   %2d) %-9s %s\n' "$i" "$w" "$(wm_path "$w")"
            i=$((i + 1))
        done
        echo "  Enter = all, or numbers like 1,3 (0 = none)."
        chosen=("${detected[@]}")
        if [ -n "$WM_CHOICE" ]; then
            chosen=()
            IFS=', ' read -r -a _sel <<< "$WM_CHOICE"
        elif ask "Wire which? [all]:"; then
            _sel=()
            if [ -n "$_ans" ]; then IFS=', ' read -r -a _sel <<< "$_ans"; fi
            if [ "${#_sel[@]}" -gt 0 ] && [ "${_sel[0]}" != "all" ]; then
                chosen=()
            fi
        else
            _sel=()
        fi
        if [ "${#_sel[@]}" -gt 0 ]; then
            for s in "${_sel[@]}"; do
                [ "$s" = "all" ] && { chosen=("${detected[@]}"); break; }
                [ "$s" = "0" ] && { chosen=(); break; }
                if [[ "$s" =~ ^[0-9]+$ ]] && [ "$s" -ge 1 ] && [ "$s" -le "${#detected[@]}" ]; then
                    chosen+=("${detected[$((s - 1))]}")
                else
                    hit=0
                    for w in "${detected[@]}"; do [ "$w" = "$s" ] && { chosen+=("$w"); hit=1; }; done
                    [ "$hit" -eq 0 ] && warn "not detected here, skipped: $s"
                fi
            done
            if [ "${#chosen[@]}" -gt 1 ]; then
                chosen=($(printf '%s\n' "${chosen[@]}" | awk '!seen[$0]++'))
            fi
        fi

        if [ "${#chosen[@]}" -gt 0 ]; then
            for w in "${chosen[@]}"; do
                case "$w" in
                    niri|hyprland|mango|sway|i3|awesome|openbox|bspwm) "wire_$w" ;;
                esac
            done
        else
            manual_snippet
        fi

        # show the manual snippet for the WMs we cannot edit
        others=0
        for w in "${chosen[@]}"; do
            case "$w" in
                dwm|qtile|xmonad|leftwm|river) others=1 ;;
            esac
        done
        [ "$others" -eq 1 ] && manual_snippet
    fi
else
    hdr "5/5  window managers: skipped (--no-config)"
    manual_snippet
fi

hdr "done"
echo "  clipboard-no-bs-daemon    : $BIN_DIR/clipboard-no-bs-daemon"
echo "  clipboard-no-bs  : $BIN_DIR/clipboard-no-bs"
echo "  history  : ${CLIP_DIR:-$HOME/.local/share/clip}"
echo "  source   : $SRC_DIR"
[ "$ASSUME_YES" -eq 0 ] && echo "  log out and back in so the daemon autostart takes effect"
