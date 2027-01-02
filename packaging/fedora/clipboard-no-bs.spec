Name:           clipboard-no-bs
Version:        0.0.2
Release:        1%{?dist}
Summary:        Lightweight clipboard history manager for X11 and Wayland
License:        AGPL-3.0-or-later
URL:            https://github.com/vedantdubal-141/clipboard-no-bs
Source0:        https://github.com/vedantdubal-141/clipboard-no-bs/releases/download/v%{version}/%{name}-%{version}.tar.gz

BuildRequires:  gcc make pkgconf-pkg-config wayland-devel wayland-protocols-devel libxcb-devel libX11-devel
Requires:       wl-clipboard xclip ImageMagick curl vulkan-loader

%description
Small C clipboard history daemon and picker. Works on Wayland
(ext-data-control) and X11/Xlibre (XFIXES), with no desktop-environment
dependency. Text and image history, pinning, emoji/GIF tabs.

%prep
%autosetup -n %{name}-%{version}

%build
make %{_smp_mflags}
make -C ui RAVEN_STATIC=1 %{_smp_mflags}

%install
make install PREFIX=%{_prefix} DESTDIR=%{buildroot}
make -C ui RAVEN_STATIC=1 install PREFIX=%{_prefix} DESTDIR=%{buildroot}

%files
%{_bindir}/clipboard-no-bs
%{_bindir}/clipboard-no-bs-daemon
%{_prefix}/lib/systemd/user/clipboard-no-bs.service
%license LICENSE-AGPL-3.0
%doc README.md public-doc

%changelog
* Sat Jan 02 2027 vedantdubal-141 <vedant.dubal.cg@gmail.com> - 0.0.2-1
- Tab-to-next-match search cycling, daemon auto-start, --help/--version flags

* Fri Dec 25 2026 vedantdubal-141 <vedant.dubal.cg@gmail.com> - 0.0.1-1
- Initial Copr package
