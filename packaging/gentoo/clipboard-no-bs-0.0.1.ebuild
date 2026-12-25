# Copyright 2026 Gentoo Authors
# Distributed under the terms of the GNU General Public License v2

EAPI=8

DESCRIPTION="Lightweight clipboard history manager for X11 and Wayland"
HOMEPAGE="https://github.com/vedantdubal-141/clipboard-no-bs"
SRC_URI="https://github.com/vedantdubal-141/clipboard-no-bs/releases/download/v${PV}/${PN}-${PV}.tar.gz"

LICENSE="AGPL-3.0"
SLOT="0"
KEYWORDS="~amd64"

RDEPEND="
    app-misc/wl-clipboard
    x11-misc/xclip
    media-gfx/imagemagick
    net-misc/curl
    media-libs/vulkan-loader
"
DEPEND="
    virtual/pkgconfig
    dev-libs/wayland
    wayland-protocols
    x11-libs/libxcb
    x11-libs/libX11
"
BDEPEND=""

src_compile() {
    emake
    emake -C ui RAVEN_STATIC=1
}

src_install() {
    emake install PREFIX="${EPREFIX}/usr" DESTDIR="${D}"
    emake -C ui RAVEN_STATIC=1 install PREFIX="${EPREFIX}/usr" DESTDIR="${D}"
    einstalldocs
}
