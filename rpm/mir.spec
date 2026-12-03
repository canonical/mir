# Force out of source build
%undefine __cmake_in_source_build

# Use clang
%bcond clang 0

# Use lld
%bcond lld 0

# Use mold
%bcond mold 0

%if %{with clang}
# Force clang toolchain
%global toolchain clang
# Disable LTO with clang
%global _lto_cflags %{nil}
%endif

# Debug build with extra compile time checks
%bcond debug 0

# Run tests by default
%bcond check 1

# Track various library soversions
%global miral_sover 8
%global mircommon_sover 14
%global mircore_sover 3
%global miroil_sover 11
%global mirplatform_sover 37
%global mirserver_sover 71
%global mirwayland_sover 7
%global mirplatformgraphics_sover 26
%global mirplatforminput_sover 11

Name:           mir
Version:        2.32.0
Release:        0%{?dist}
Summary:        Next generation Wayland display server toolkit

# mircommon is LGPL-2.1-only/LGPL-3.0-only, everything else is GPL-2.0-only/GPL-3.0-only, built with Rust dependencies
License:        (GPL-2.0-only or GPL-3.0-only) and (LGPL-2.1-only or LGPL-3.0-only)
URL:            https://canonical.com/mir
Source0:        https://github.com/canonical/%{name}/releases/download/v%{version}/%{name}-%{version}.tar.xz

%if %{with clang}
BuildRequires:  clang
%else
BuildRequires:  gcc-c++
%endif
%if %{with lld}
BuildRequires:  lld
%endif
%if %{with mold}
BuildRequires:  mold
%endif
BuildRequires:  cmake, ninja-build, diffutils, doxygen, graphviz, lcov, gcovr
BuildRequires:  /usr/bin/xsltproc
BuildRequires:  boost-devel
BuildRequires:  python3
BuildRequires:  glm-devel
BuildRequires:  glog-devel, lttng-ust-devel, systemtap-sdt-devel
BuildRequires:  gflags-devel
BuildRequires:  python3-pillow
BuildRequires:  cargo-rpm-macros >= 24

# Everything detected via pkgconfig
BuildRequires:  pkgconfig(egl)
BuildRequires:  pkgconfig(epoxy)
BuildRequires:  pkgconfig(freetype2)
BuildRequires:  pkgconfig(gbm) >= 9.0.0
BuildRequires:  pkgconfig(glesv2)
BuildRequires:  pkgconfig(glib-2.0)
BuildRequires:  pkgconfig(gmock) >= 1.8.0
BuildRequires:  pkgconfig(gio-2.0)
BuildRequires:  pkgconfig(gio-unix-2.0)
BuildRequires:  pkgconfig(gtest) >= 1.8.0
BuildRequires:  pkgconfig(libdisplay-info)
BuildRequires:  pkgconfig(libdrm)
BuildRequires:  pkgconfig(libevdev)
BuildRequires:  pkgconfig(libinput)
BuildRequires:  pkgconfig(libudev)
BuildRequires:  pkgconfig(libxml++-5.0)
BuildRequires:  pkgconfig(nettle)
BuildRequires:  pkgconfig(umockdev-1.0) >= 0.6
BuildRequires:  pkgconfig(uuid)
BuildRequires:  pkgconfig(wayland-server)
BuildRequires:  pkgconfig(wayland-client) >= 1.24
BuildRequires:  pkgconfig(xcb)
BuildRequires:  pkgconfig(xcb-composite)
BuildRequires:  pkgconfig(xcb-xfixes)
BuildRequires:  pkgconfig(xcb-render)
BuildRequires:  pkgconfig(xcursor)
BuildRequires:  pkgconfig(xkbcommon)
BuildRequires:  pkgconfig(xkbcommon-x11)
BuildRequires:  pkgconfig(yaml-cpp)
BuildRequires:  pkgconfig(wlcs)

# pkgconfig(egl) is now from glvnd, so we need to manually pull this in for the Mesa specific bits...
BuildRequires:  mesa-libEGL-devel

# For some reason, this doesn't get pulled in automatically into the buildroot
BuildRequires:  libatomic

# For detecting the font for CMake
BuildRequires:  gnu-free-sans-fonts

# For validating the desktop file for mir-demos
BuildRequires:  %{_bindir}/desktop-file-validate

# For the tests
BuildRequires:  dbus-daemon
BuildRequires:  python3-dbusmock
BuildRequires:  xorg-x11-server-Xwayland

# Add architectures as verified to work
%ifarch %{ix86} x86_64 %{arm} aarch64
BuildRequires:  valgrind
%endif


%description
Mir is a Wayland display server toolkit for Linux systems,
with a focus on efficiency, robust operation,
and a well-defined driver model.

%package devel
Summary:       Development files for Mir
Requires:      %{name}-common-libs%{?_isa} = %{?epoch:%{epoch}:}%{version}-%{release}
Requires:      %{name}-server-libs%{?_isa} = %{?epoch:%{epoch}:}%{version}-%{release}
Requires:      %{name}-lomiri-libs%{?_isa} = %{?epoch:%{epoch}:}%{version}-%{release}
Requires:      %{name}-test-libs-static%{?_isa} = %{?epoch:%{epoch}:}%{version}-%{release}
# Documentation can no longer be built properly
Obsoletes:     %{name}-doc < 2.15.0

%description devel
This package provides the development files to create compositors
built on Mir.

%package internal-devel
Summary:       Development files for Mir exposing private internals
Requires:      %{name}-devel%{?_isa} = %{?epoch:%{epoch}:}%{version}-%{release}

%description internal-devel
This package provides extra development files to create compositors
built on Mir that need access to private internal interfaces.

%package common-libs
Summary:       Common libraries for Mir
License:       LGPL-2.1-only or LGPL-3.0-only
# mirclient is gone...
Obsoletes:     %{name}-client-libs < 2.6.0
# debug extension for mirclient is gone...
Obsoletes:     %{name}-client-libs-debugext < 1.6.0
# mir utils are gone...
Obsoletes:     %{name}-utils < 2.0.0
# Ensure older mirclient doesn't mix in
Conflicts:     %{name}-client-libs < 2.6.0

%description common-libs
This package provides the libraries common to be used
by Mir clients or Mir servers.

%package lomiri-libs
Summary:       Lomiri compatibility libraries for Mir
License:       GPL-2.0-only or GPL-3.0-only
Requires:      %{name}-common-libs%{?_isa} = %{?epoch:%{epoch}:}%{version}-%{release}
Requires:      %{name}-server-libs%{?_isa} = %{?epoch:%{epoch}:}%{version}-%{release}

%description lomiri-libs
This package provides the libraries for Lomiri to use Mir
as a Wayland compositor.

%package server-libs
Summary:       Server libraries for Mir
License:       GPL-2.0-only or GPL-3.0-only
Requires:      %{name}-common-libs%{?_isa} = %{?epoch:%{epoch}:}%{version}-%{release}

%description server-libs
This package provides the libraries for applications
that use the Mir server.

%package test-tools
Summary:       Testing tools for Mir
License:       GPL-2.0-only or GPL-3.0-only
Requires:      %{name}-server-libs%{?_isa} = %{?epoch:%{epoch}:}%{version}-%{release}
Recommends:    %{name}-demos
Recommends:    glmark2
Recommends:    xorg-x11-server-Xwayland
Requires:      wlcs
# mir-perf-framework is no more...
Obsoletes:     python3-mir-perf-framework < 2.6.0
# Ensure mir-perf-framework is not installed
Conflicts:     python3-mir-perf-framework < 2.6.0

%description test-tools
This package provides tools for testing Mir.

%package demos
Summary:       Demonstration applications using Mir
License:       GPL-2.0-only or GPL-3.0-only
Requires:      %{name}-server-libs%{?_isa} = %{?epoch:%{epoch}:}%{version}-%{release}
Requires:      inotify-tools
Requires:      hicolor-icon-theme
Requires:      xorg-x11-server-Xwayland
Requires:      xkeyboard-config
# For some of the demos
Requires:      gnu-free-sans-fonts

%description demos
This package provides applications for demonstrating
the capabilities of the Mir display server.

%package test-libs-static
Summary:       Testing framework library for Mir
License:       GPL-2.0-only or GPL-3.0-only
Requires:      %{name}-devel%{?_isa} = %{?epoch:%{epoch}:}%{version}-%{release}

%description test-libs-static
This package provides the static library for building
Mir unit and integration tests.


%prep
%autosetup
%cargo_prep


%generate_buildrequires
%cargo_generate_buildrequires


%conf
%cmake	-GNinja \
	%{?with_debug:-DCMAKE_BUILD_TYPE=Debug} \
	%{!?with_debug:-DMIR_FATAL_COMPILE_WARNINGS=OFF} \
	%{?with_lld:-DMIR_USE_LD=lld} \
	%{?with_mold:-DMIR_USE_LD=mold} \
	-DMIR_USE_PRECOMPILED_HEADERS=OFF \
	-DCMAKE_INSTALL_LIBEXECDIR="usr/libexec/mir" \
	-DMIR_PLATFORM="atomic-kms;gbm-kms;wayland;x11"


%build
%cmake_build
%cargo_license_summary
%{cargo_license} > LICENSE.dependencies


%install
%cmake_install


%check
%if %{with check}
export XDG_RUNTIME_DIR=$(mktemp -d)
%ctest
rm -rf $XDG_RUNTIME_DIR
%endif
desktop-file-validate %{buildroot}%{_datadir}/applications/miral-shell.desktop


%files devel
%license COPYING.*
%{_bindir}/mir_wayland_generator
%{_libdir}/libmir*.so
%{_libdir}/pkgconfig/mir*.pc
%exclude %{_libdir}/pkgconfig/mir*internal.pc
%{_includedir}/mir*/
%exclude %{_includedir}/mir*internal/

%files internal-devel
%license COPYING.*
%{_libdir}/pkgconfig/mir*internal.pc
%{_includedir}/mir*internal/

%files common-libs
%license COPYING.LGPL*
%doc README.md
%{_libdir}/libmircore.so.%{mircore_sover}
%{_libdir}/libmircommon.so.%{mircommon_sover}
%{_libdir}/libmirplatform.so.%{mirplatform_sover}
%dir %{_libdir}/%{name}

%files lomiri-libs
%license COPYING.GPL*
%doc README.md
%{_libdir}/libmiroil.so.%{miroil_sover}

%files server-libs
%license COPYING.GPL* LICENSE.dependencies
%doc README.md
%{_libdir}/libmiral.so.%{miral_sover}
%{_libdir}/libmirserver.so.%{mirserver_sover}
%{_libdir}/libmirwayland.so.%{mirwayland_sover}
%dir %{_libdir}/%{name}/server-platform
%{_libdir}/%{name}/server-platform/graphics-atomic-kms.so.%{mirplatformgraphics_sover}
%{_libdir}/%{name}/server-platform/graphics-gbm-kms.so.%{mirplatformgraphics_sover}
%{_libdir}/%{name}/server-platform/graphics-wayland.so.%{mirplatformgraphics_sover}
%{_libdir}/%{name}/server-platform/input-evdev.so.%{mirplatforminput_sover}
%{_libdir}/%{name}/server-platform/input-evdev-rs.so.%{mirplatforminput_sover}
%{_libdir}/%{name}/server-platform/renderer-egl-generic.so.%{mirplatformgraphics_sover}
%{_libdir}/%{name}/server-platform/server-virtual.so.%{mirplatformgraphics_sover}
%{_libdir}/%{name}/server-platform/server-x11.so.%{mirplatformgraphics_sover}

%files test-tools
%license COPYING.GPL*
%{_bindir}/mir-*test*
%{_bindir}/mir_*test*
%dir %{_libdir}/%{name}/tools
%{_libdir}/%{name}/tools/libmirserverlttng.so
%dir %{_libdir}/%{name}
%{_libdir}/%{name}/miral_wlcs_integration.so
%dir %{_libdir}/%{name}/server-platform
%{_libdir}/%{name}/server-platform/graphics-dummy.so.%{mirplatformgraphics_sover}
%{_libdir}/%{name}/server-platform/input-stub.so.%{mirplatforminput_sover}
%{_libdir}/%{name}/server-platform/renderer-software-blitter.so.%{mirplatformgraphics_sover}
%{_datadir}/%{name}/expected_wlcs_failures.list

%files test-libs-static
%license COPYING.GPL*
%{_libdir}/libmir-test-assist.a
%{_libdir}/libmir-test-assist-internal.a

%files demos
%license COPYING.GPL*
%doc README.md
%{_bindir}/mir_demo_*
%{_bindir}/mir-x11-kiosk*
%{_bindir}/miral-*
%{_datadir}/applications/miral-shell.desktop
%{_datadir}/icons/hicolor/scalable/apps/spiral-logo.svg


%changelog
* Thu Dec 03 2026 Mir CI Bot <mir-ci-bot@canonical.com> - 2.32.0-1
- New upstream release 2.32.0

  - ABI summary:

    - miral ABI unchanged at 8
    - mircommon ABI unchanged at 14
    - mircore ABI unchanged at 3
    - miroil ABI bumped to 11
    - mirplatform ABI bumped to 37
    - mirserver ABI  bumped to 71
    - mirwayland ABI unchanged at 7
    - mirplatformgraphics ABI  bumped to 26
    - mirinputplatform ABI unchanged at 11

  - Enhancements:

    - miroil: support keyboard events via `dispatch_input_event()` [#5327](https://github.com/canonical/mir/pull/5327)
    - miroil: Adds BasicTextInputHub for compositors trying to access IMEs for processing inputs for themselves
      [#5437](https://github.com/canonical/mir/pull/5437)
    - customize ssd [#5377](https://github.com/canonical/mir/pull/5377)
    - SSD: Ellipsize long window titles in the middle [#5394](https://github.com/canonical/mir/pull/5394)
    - Rounded corners are only for restored windows [#5442](https://github.com/canonical/mir/pull/5442)
    - Constrain popup positioners to the application zone [#5385](https://github.com/canonical/mir/pull/5385)
    - platforms/wayland: Retry event poll()ing on interrupted syscall
      [#5375](https://github.com/canonical/mir/pull/5375)
    - Use Rectangle::centre() for rectangle midpoints [#5345](https://github.com/canonical/mir/pull/5345)
    - feat: software blitter rendering provider [#5270](https://github.com/canonical/mir/pull/5270)
    - Full implementation of the blitter::Renderer [#5339](https://github.com/canonical/mir/pull/5339)
    - Prefer ptyxis in miral-terminal [#5383](https://github.com/canonical/mir/pull/5383)
    - Add a std::formatter for std::exception [#5346](https://github.com/canonical/mir/pull/5346)
    - atomic-kms: implement `plan_presentation` [#5380](https://github.com/canonical/mir/pull/5380)
    - atomic-kms: build and validate one mixed proposal [#5419](https://github.com/canonical/mir/pull/5419)

  - Bugs fixed:

    - XdgPositionerStable::ensure_complete(): report error on the right object
      [#5362](https://github.com/canonical/mir/pull/5362)
    - Fix for keyboard LEDs not working once a device's keymap is replaced
      [#5371](https://github.com/canonical/mir/pull/5371)

  - Documentation:

    - Update README to highlight Office Hours and provide examples of downstream projects
      [#5381](https://github.com/canonical/mir/pull/5381)
    - doc: update documentation on use of privileged Wayland extensions
      [#5289](https://github.com/canonical/mir/pull/5289)


* Wed Nov 04 2026 Mir CI Bot <mir-ci-bot@canonical.com> - 2.31.0-1
- New upstream release 2.31.0

  - ABI summary:

    - miral ABI unchanged at 8
    - mircommon ABI bumped to 14
    - mircore ABI unchanged at 3
    - miroil ABI unchanged at 10
    - mirplatform ABI bumped to 36
    - mirserver ABI bumped to 70
    - mirwayland ABI unchanged at 7
    - mirplatformgraphics ABI bumped to 25
    - mirinputplatform ABI unchanged at 11

  - Enhancements:

    - Add freely positioned magnification with on-screen controls (#5135, #5207)
    - Add MirAL output configuration API (#5224)
    - Support foreign buffers, xdg-decoration v2 and mir-shell-v1 v2 (#5203, #5274, #5239, #5343)
    - Expose sandbox metadata and physical output addresses (#5209, #5291)

  - Bugs fixed:

    - Scale touch input for output transforms and support circular scrolling (#5292, #5246)
    - Avoid filtering input triggers too aggressively (#5249)
    - Recover after presentation failures and honor output filters and transforms (#5336, #5310)
    - Confirm applied output configurations and smooth MirAL splash-screen fades (#5259, #5321, #5297)

  - Documentation:

    - Document freely positioned magnification and its controls (#5135)

* Thu Sep 24 2026 Mir CI Bot <mir-ci-bot@canonical.com> - 2.30.0-1

- New upstream release 2.30.0

  - ABI summary:

    - miral ABI unchanged at 8
    - mircommon ABI unchanged at 13
    - mircore ABI unchanged at 3
    - miroil ABI unchanged at 10
    - mirplatform ABI unchanged at 35
    - mirserver ABI bumped to 69
    - mirwayland ABI unchanged at 7
    - mirplatformgraphics ABI unchanged at 24
    - mirinputplatform ABI unchanged at 11

  - Enhancements:

    - [Wayland] Add `wl_fixes` support [#5193](https://github.com/canonical/mir/pull/5193) (@andogq's first contribution!)
    - Add a typed wrapper for `wl_array` [#5194](https://github.com/canonical/mir/pull/5194) (@yashsolctl's first contribution!)
    - workshop: add `run nest <shell>` [#5089](https://github.com/canonical/mir/pull/5089)
    - Require Rust when building Mir and package the Rust evdev input platform [#5185](https://github.com/canonical/mir/pull/5185)
    - Build with libxml++ 5.0 where available, with a libxml++ 2.6 fallback for older distributions [#5182](https://github.com/canonical/mir/pull/5182), [#5201](https://github.com/canonical/mir/pull/5201)

  - Bugs fixed:

    - Fix horizontal scroll-speed configuration [#5151](https://github.com/canonical/mir/pull/5151)
    - Do not treat attached surfaces, such as on-screen keyboards, as kiosk windows [#5157](https://github.com/canonical/mir/pull/5157)
    - Report wl_surface role conflicts using the correct Wayland protocol error [#5005](https://github.com/canonical/mir/pull/5005)
    - Ensure pointer enter and leave events see the final surface geometry after window-management changes [#5165](https://github.com/canonical/mir/pull/5165)
    - Safely handle unmanaged surfaces in `window_at()` [#5187](https://github.com/canonical/mir/pull/5187)
    - Set the cursor role on hidden cursor surfaces [#5168](https://github.com/canonical/mir/pull/5168)
    - Reuse the screen-shooter renderer and handle output resizing correctly [#5119](https://github.com/canonical/mir/pull/5119)
    - Fix GBM/KMS multi-display configurations that do not use clone mode [#5126](https://github.com/canonical/mir/pull/5126)

  - Documentation:

    - Clarify input-trigger protocol descriptions [#5074](https://github.com/canonical/mir/pull/5074)
    - Add a project roadmap [#5179](https://github.com/canonical/mir/pull/5179)
    - Document the release-burning process [#5211](https://github.com/canonical/mir/pull/5211)
    - Update the supported environments for release testing [#5140](https://github.com/canonical/mir/pull/5140)


  - ABI summary:

    - miral ABI bumped to 8
    - mircommon ABI bumped to 13
    - mircore ABI bumped to 3
    - miroil ABI bumped to 10
    - mirplatform ABI bumped to 35
    - mirserver ABI bumped to 68
    - mirwayland ABI bumped to 7
    - mirplatformgraphics ABI bumped to 24
    - mirinputplatform ABI bumped to 11

  - Enhancements:

    - [Wayland] Implement xdg-dialog-v1 Wayland protocol [#4790](https://github.com/canonical/mir/pull/4790), [#5122](https://github.com/canonical/mir/pull/5122)
    - [Wayland] Add support for the ext_foreign_toplevel_image_capture_source_manager_v1 extension [#5002](https://github.com/canonical/mir/pull/5002)
    - [Wayland] Add support for taking a screenshot of a single surface [#4936](https://github.com/canonical/mir/pull/4936)
    - [Wayland] Implement wl_region::subtract and tidy wl_region::add [#5003](https://github.com/canonical/mir/pull/5003)
    - Add a touch emulator to map mouse clicks and drags to touch events [#5091](https://github.com/canonical/mir/pull/5091)
    - Add command-line logging configuration [#4928](https://github.com/canonical/mir/pull/4928)
    - [miral] Add `register_log_filtering_config` convenience helper [#4937](https://github.com/canonical/mir/pull/4937)
    - [live config] Support for override directory [#4781](https://github.com/canonical/mir/pull/4781)
    - [graphics] Add bytes-per-pixel to DRMFormat and use it for SHM stride validation [#5000](https://github.com/canonical/mir/pull/5000)
    - [evdev-rs] Remove the blocking future await when grabbing a device file descriptor [#4960](https://github.com/canonical/mir/pull/4960)

  - Renovations:

    - Migrate to C++26 [#5028](https://github.com/canonical/mir/pull/5028)
    - Rebase on newest distro releases [#4738](https://github.com/canonical/mir/pull/4738)
    - [miral] Use std::span in interfaces where possible [#5078](https://github.com/canonical/mir/pull/5078)
    - [miral] Ref qualify WindowSpecification properties [#5081](https://github.com/canonical/mir/pull/5081)
    - [miral] Tidy up the WindowManagementPolicy hierarchy [#5072](https://github.com/canonical/mir/pull/5072)
    - Remove prompt sessions [#5045](https://github.com/canonical/mir/pull/5045)
    - Remove EGLStream support [#5044](https://github.com/canonical/mir/pull/5044)
    - Remove wl-drm support in favour of DMA-BUF [#5061](https://github.com/canonical/mir/pull/5061)
    - Remove deprecated APIs [#5018](https://github.com/canonical/mir/pull/5018), [#5021](https://github.com/canonical/mir/pull/5021), [#5057](https://github.com/canonical/mir/pull/5057)
    - Drop obsolete `WindowManager::{add,remove}_display()` methods [#5023](https://github.com/canonical/mir/pull/5023)
    - Drop `ServerConfiguration::the_screen_shooter()` [#5085](https://github.com/canonical/mir/pull/5085)
    - Drop AutoJoinThread [#5066](https://github.com/canonical/mir/pull/5066) and assorted dead code [#5058](https://github.com/canonical/mir/pull/5058), [#5076](https://github.com/canonical/mir/pull/5076), [#5084](https://github.com/canonical/mir/pull/5084)
    - Update DecorationProvider to xdg-shell [#4939](https://github.com/canonical/mir/pull/4939)

  - Bugs fixed:

    - wayland platform: two fixes for running Mir nested under another compositor [#5020](https://github.com/canonical/mir/pull/5020) (thanks @Azkali!)
    - miral: fix constrain resizes of windows without a size [#4979](https://github.com/canonical/mir/pull/4979) (thanks @muhammad23012009!)
    - Validate all inputs to wl_shm_pool::create_buffer [#4885](https://github.com/canonical/mir/pull/4885)
    - frontend_wayland: raise invalid_fd when an SHM pool fd cannot be mapped [#5010](https://github.com/canonical/mir/pull/5010)
    - frontend_wayland: reject xdg_toplevel max size smaller than min size [#5008](https://github.com/canonical/mir/pull/5008)
    - Raise invalid_offset for non-zero wl_surface.attach offset (v5+) [#5004](https://github.com/canonical/mir/pull/5004)
    - Raise invalid_size from xdg_surface.set_window_geometry [#5006](https://github.com/canonical/mir/pull/5006)
    - Validate the serial in xdg_surface.ack_configure [#5007](https://github.com/canonical/mir/pull/5007)
    - Track what type of data offer is being provided and validate requests [#4935](https://github.com/canonical/mir/pull/4935)
    - Ensure no loops in toplevel parents [#4894](https://github.com/canonical/mir/pull/4894)
    - [miral] ApplicationSwitcher: use whatever identity we have rather than treating a window as a "ghost" [#5083](https://github.com/canonical/mir/pull/5083). Fix late toplevel identity [#5131](https://github.com/canonical/mir/pull/5131)
    - Return early from `{add,drop}_input_trigger_event` to avoid logging incorrectly [#5082](https://github.com/canonical/mir/pull/5082)
    - ShmBacking: fix ignored `std::expected` return values [#5024](https://github.com/canonical/mir/pull/5024) and switch `current_mapping` to `std::atomic` [#5026](https://github.com/canonical/mir/pull/5026)
    - [miral] add missing `PhysicalSizeMM::operator==` [#5037](https://github.com/canonical/mir/pull/5037) and constructor [#5035](https://github.com/canonical/mir/pull/5035) symbols
    - Fix FTBFS on amd64v3 [#5060](https://github.com/canonical/mir/pull/5060), [#5127](https://github.com/canonical/mir/pull/5127)
    - refactor(x11): isolate the xcb XKB include workaround [#5121](https://github.com/canonical/mir/pull/5121)

  - Documentation:

    - doc: update to Sphinx Stack 2 [#5050](https://github.com/canonical/mir/pull/5050)
    - docs: update documentation for configuring screencasting via ext-image-copy-capture [#5036](https://github.com/canonical/mir/pull/5036)
    - Document the Mir config override mechanism [#5077](https://github.com/canonical/mir/pull/5077)
    - How to test Mir for a release [#4992](https://github.com/canonical/mir/pull/4992)
    - Fix documentation errors in input trigger protocols [#5070](https://github.com/canonical/mir/pull/5070)
    - doc: fix "Release notes" title and links [#5062](https://github.com/canonical/mir/pull/5062)
    - doc: use `-dev` version outside of release branches [#5056](https://github.com/canonical/mir/pull/5056)
    - Spelling fixes and skill [#5011](https://github.com/canonical/mir/pull/5011)
    - Expand copilot instructions with build, CI, ABI and protocol integration guides [#4913](https://github.com/canonical/mir/pull/4913), and commenting/review guidance [#5094](https://github.com/canonical/mir/pull/5094)

* Fri Jun 05 2026 Mir CI Bot <mir-ci-bot@canonical.com> - 2.28.0-1

- New upstream release 2.28.0

  - ABI summary:

    - miral ABI unchanged at 7
    - mircommon ABI unchanged at 12
    - mircore ABI unchanged at 2
    - miroil ABI unchanged at 8
    - mirplatform ABI unchanged at 34
    - mirserver ABI unchanged at 67
    - mirwayland ABI bumped to 6
    - mirplatformgraphics ABI unchanged at 23
    - mirinputplatform ABI unchanged at 10

  - Enhancements:

    - Implement org_kde_kwin_server_decoration [#4956](https://github.com/canonical/mir/pull/4956) (thanks @tsimonq2!)
    - Accept EGL_TEXTURE_EXTERNAL_WL [#4888](https://github.com/canonical/mir/pull/4888) (thanks @Azkali!)
    - use std::format\* instead of snprintf in xwayland_spawner.cpp [#4793](https://github.com/canonical/mir/pull/4793) (thanks @yotam-medini!)
    - Fixes TICS violations in wayland_connector.cpp [#4804](https://github.com/canonical/mir/pull/4804) (thanks @DigraJatin!)
    - Eliminate tmpnam [#4813](https://github.com/canonical/mir/pull/4813) (thanks @yotam-medini!)
    - Fix TICS violation of pointer arithmetic on polymorphic object, Use void\* as map key [#4827](https://github.com/canonical/mir/pull/4827) (thanks @DigraJatin!)
    - correct include paths pkgconfig [#4907](https://github.com/canonical/mir/pull/4907) (thanks @sfalken!)
    - improve Ctrl+Shift+Numlock toggle shortcut [#4812](https://github.com/canonical/mir/pull/4812) (thanks @deepakshirkem!)
    - [wayland-rs] Generating implementations for Wayland events so that they can be sent from C++ to Rust to Wayland clients [#4785](https://github.com/canonical/mir/pull/4785)
    - [wayland-rs] Generating global registration methods for wayland-rs [#4825](https://github.com/canonical/mir/pull/4825)
    - [wayland-rs] Adding the ability to post an error on any object [#4843](https://github.com/canonical/mir/pull/4843)
    - [wayland-rs] Implement a C++ friendly Wayland client and WaylandServerNotificationHandler for receiving notifications about new clients (and beyond) [#4848](https://github.com/canonical/mir/pull/4848)
    - [live config] Re-implement array clearing in BasicStore and IniFile [#4914](https://github.com/canonical/mir/pull/4914)
    - [live config] Apply live configuration in `start_callback()` [#4978](https://github.com/canonical/mir/pull/4978)
    - [live config] Add tests for `IniFile` failure modes [#4847](https://github.com/canonical/mir/pull/4847)
    - [graphics] Add `MIR_PIN_COMPOSITING_TO` to allow pinning a certain provider for display [#4958](https://github.com/canonical/mir/pull/4958)
    - Initial implementation of the new logging API [#4895](https://github.com/canonical/mir/pull/4895)
    - Add support for WLCS keyboard [#4716](https://github.com/canonical/mir/pull/4716)
    - workshop: initial definiton [#4965](https://github.com/canonical/mir/pull/4965)

  - Bugs fixed:

    - [evdev] Fix FDs being removed by libinput [#4853](https://github.com/canonical/mir/pull/4853) (thanks @muhammad23012009!)
    - fix(console): restore previously active VT on LinuxVirtualTerminal teardown [#4842](https://github.com/canonical/mir/pull/4842) (thanks @AristoChen!)
    - Fix - #4552, gmtime is not thread safe [#4972](https://github.com/canonical/mir/pull/4972) (thanks @DigraJatin!)
    - [evdev-input-rs] Fix input lockup after VT switch [#4791](https://github.com/canonical/mir/pull/4791)
    - Fix copy-paste error with setting positioner constraint adjusment [#4869](https://github.com/canonical/mir/pull/4869)
    - graphics: fix leak in `DisplayInfo` [#4877](https://github.com/canonical/mir/pull/4877)
    - Fix boolean logic checking for DnD actions [#4892](https://github.com/canonical/mir/pull/4892)
    - fix-wrong-foreign-toplevel-logic [#4957](https://github.com/canonical/mir/pull/4957)
    - Apply live touchpad config at startup and correct disable-with-external-mouse mapping [#4943](https://github.com/canonical/mir/pull/4943)
    - Fix environment variables being overwritten when they match on prefix [#4966](https://github.com/canonical/mir/pull/4966)
    - Upstream fixes to application switcher [#4945](https://github.com/canonical/mir/pull/4945)

  - Documentation:

    - server: fix 'occured' -> 'occurred' in shm_backing.h doc comments [#4854](https://github.com/canonical/mir/pull/4854) (thanks @SAY-5!)
    - Fix 'occured' -> 'occurred' typos in toolkit event headers and hover click [#4861](https://github.com/canonical/mir/pull/4861) (thanks @SAY-5!)
    - Document XDG Portals support [#4868](https://github.com/canonical/mir/pull/4868)
    - doc: add "Release a new Mir version" page [#4906](https://github.com/canonical/mir/pull/4906)

  - New Contributors

    - @muhammad23012009 made their first contribution in https://github.com/canonical/mir/pull/4853
    - @deepakshirkem made their first contribution in https://github.com/canonical/mir/pull/4812
    - @SAY-5 made their first contribution in https://github.com/canonical/mir/pull/4861
    - @AristoChen made their first contribution in https://github.com/canonical/mir/pull/4842
    - @tsimonq2 made their first contribution in https://github.com/canonical/mir/pull/4956

* Thu Apr 16 2026 Mir CI Bot <mir-ci-bot@canonical.com> - 2.26.0-1

- New upstream release 2.26.0

  - ABI summary:

    - miral ABI unchanged at 7
    - mircommon ABI bumped to 12
    - mircore ABI unchanged at 2
    - miroil ABI unchanged at 8
    - mirplatform ABI unchanged at 34
    - mirserver ABI bumped to 67
    - mirwayland ABI unchanged at 5
    - mirplatformgraphics ABI unchanged at 23
    - mirinputplatform ABI unchanged at 10

  - Enhancements:

    - [evdev-rs] Implementing touch events in the evdev-rs platform [#4671](https://github.com/canonical/mir/pull/4671)
    - [evdev-rs] Fix missing initial events in evdev-rs [#4780](https://github.com/canonical/mir/pull/4780)
    - [evdev-rs] Add input event reporting to the evdev-rs input platform [#4769](https://github.com/canonical/mir/pull/4769)
    - [evdev-rs] Cleanup of the device module in evdev-rs [#4722](https://github.com/canonical/mir/pull/4722)
    - [evdev-rs] Fix evdev-rs pointer events by moving button state to per-device storage [#4680](https://github.com/canonical/mir/pull/4680)
    - [evdev-rs] Refactor the event processing logic in evdev-rs to increase clarity [#4740](https://github.com/canonical/mir/pull/4740)
    - [wayland-rs] Started implementing Wayland frontend in Rust
    - Allow CursorObservers to monitor when the cursor image changes [#4579](https://github.com/canonical/mir/pull/4579)
    - Add requires clauses to libmiral templates [#4764](https://github.com/canonical/mir/pull/4764)
    - [Wayland] ext-input-triggers - MVP (V1) [#4328](https://github.com/canonical/mir/pull/4328)
    - [Wayland] Implement ext-input-triggers [#4410](https://github.com/canonical/mir/pull/4410)
    - [Wayland] Update `ext-input-trigger-action-v1.xml` to add more details about token validity and availability [#4770](https://github.com/canonical/mir/pull/4770)
    - [Wayland] Partial implementation of ext_image_copy_capture_v1 cursor sessions [#4632](https://github.com/canonical/mir/pull/4632)
    - [Wayland] Send the cursor image via `ext_image_copy_capture_v1` [#4685](https://github.com/canonical/mir/pull/4685)
    - feature: replace `strerror()` with thread safe version(`strerror_r()`) [#4590](https://github.com/canonical/mir/pull/4590)
    - feature: Move logging APIs (and defaults) to mircore [#4644](https://github.com/canonical/mir/pull/4644)
    - CursorObserverMultiplexer sends the initial state to newly registered CursorObservers [#4662](https://github.com/canonical/mir/pull/4662)
    - Refactor `MinimalWindowManager` for better specialization [#4666](https://github.com/canonical/mir/pull/4666)
    - Add the ability to set the alpha of a Window and retrieve it via WindowInfo [#4704](https://github.com/canonical/mir/pull/4704)

  - Bugs fixed:

    - BasicXCBConnection::destroy_window calls xcb_map_window instead of xcb_destroy_window [#4560](https://github.com/canonical/mir/issues/4560)
    - XCB replies not always freed [#4559](https://github.com/canonical/mir/issues/4559)
    - Making videos fullscreen in Google Chrome fails if the window isn't already fullscreen [#4688](https://github.com/canonical/mir/issues/4688)
    - [X11] Set `_NET_CLIENT_LIST_STACKING` [#2023](https://github.com/canonical/mir/issues/2023)
    - Fatal signal handling is wildly unsafe [#2658](https://github.com/canonical/mir/issues/2658)
    - `DRM_CLIENT_CAP_ATOMIC` check is performed with wrong ioctl call [#4774](https://github.com/canonical/mir/issues/4774)
    - Clean up and improve `mgk::find_crtc_with_primary_plane` [#3972](https://github.com/canonical/mir/issues/3972)
    - If a surface has an opaque region BUT the alpha is not 1.0, then we shouldn't use it as an occlusion [#4696](https://github.com/canonical/mir/issues/4696)

  - New Contributors

    - @DiegoOst made their first contribution in https://github.com/canonical/mir/pull/4572
    - @magedss made their first contribution in https://github.com/canonical/mir/pull/4582
    - @aliihsancengiz made their first contribution in https://github.com/canonical/mir/pull/4591
    - @thomaskroi1996 made their first contribution in https://github.com/canonical/mir/pull/4576
    - @DigraJatin made their first contribution in https://github.com/canonical/mir/pull/4593
    - @pierre-l made their first contribution in https://github.com/canonical/mir/pull/4697
    - @yotam-medini made their first contribution in https://github.com/canonical/mir/pull/4750
    - @krzysztof-buczak-red made their first contribution in https://github.com/canonical/mir/pull/4776

* Fri Dec 19 2025 Michał Sawicz <michal.sawicz@canonical.com> - 2.26.0~rc-1
- Begin development for 2.26.0 release

* Wed Dec 17 2025 Mir CI Bot <mir-ci-bot@canonical.com> - 2.25.2-1

- Bugs fixed:
  - PkgConf isn't finding xkbcommon.h on openSUSE Tumbleweed [#4544](https://github.com/canonical/mir/pull/4544)
  - libmirplatform-dev does not upgrade if mir-renderer-gl-dev is installed [#4563](https://github.com/canonical/mir/pull/4563)

* Mon Dec 15 2025 Mir CI Bot <mir-ci-bot@canonical.com> - 2.25.1-1

- Bug fix for PkgConf files missing versions [#4554](https://github.com/canonical/mir/pull/4554)

* Fri Dec 12 2025 Mir CI Bot <mir-ci-bot@canonical.com> - 2.25.0-1

- New upstream release 2.25.0

  - ABI summary:
    - miral ABI unchanged at 7
    - mircommon ABI unchanged at 11
    - mircore ABI unchanged at 2
    - miroil ABI unchanged at 8
    - mirplatform ABI bumped to 34
    - mirserver ABI bumped to 66
    - mirwayland ABI unchanged at 5
    - mirplatformgraphics ABI unchanged at 23
    - mirinputplatform ABI unchanged at 10

  - Enhancements:
    - [Wayland] Add support for the ext_foreign_toplevel_list_v1 extension
    - [Wayland] Implement ext-data-control
    - [Wayland] Partial implementation of ext-image-capture-source and
      ext-image-copy-capture Wayland extensions
    - Rework wayland extension management so that connections originating from
      the server can always use the required extensions
    - Implementation of an evdev platform in rust
    - Added copilot instructions
    - Roll mir-renderer-gl (et alia) into mirplatform
    - Publish the mirplatform headers used outside mirplatform
    - Improve Cursor Scale animation
    - Implement LocatePointer
    - Implement ApplicationSwitcher
    - Implement the StandardApplicationSwitcher for ease of use
    - New FloatingWindowManager and deprecate MinimalWindowManager
    - Handle opaque regions of transparent surfaces
    - Log security events according to OWASP format
    - Add geometry::Value generic accessors for type-safe value conversion
    - Move mir::report_exception() to mircore

  - Bugs fixed:
    - Cursor icons don't change with XTerm (#4134)
    - Fix magnifier filter not consuming events when magnifications is
      greater/less than the max/min (#4386)
    - If no specified cursor theme loads, then internal theme (#439)
    - Renderer: Ensure current EGL context when destroying GL resources (#4460)
    - Fix XWayland menu positioning by initializing spec from cached geometry
      (#4512)
    - [Wayland] Implement wl_subsurface.place_above and place_below with parent
      z-ordering (#4332)
    - WindowInfo::clip_area is incorrect if the output is scaled (#4484)
    - Check DRM_CAP_SYNCOBJ_TIMELINE in platform layer before providing
      DRMRenderingProvider
    - Fix cursor size getting truncated after scaling leading to crash (#4377)
    - Intermittent crash (#4323)

  - Documentation:
     - Add Release Notes template
     - Update the input platform explanation to include information about threading
     - Refresh some links

* Fri Nov 21 2025 Michał Sawicz <michal.sawicz@canonical.com> - 2.23.0-1
- Update to 2.23.0

* Tue Aug 26 2025 Neal Gompa <ngompa@fedoraproject.org> - 2.22.0-1
- Update to 2.22.0

* Thu Jul 24 2025 Fedora Release Engineering <releng@fedoraproject.org> - 2.21.1-2
- Rebuilt for https://fedoraproject.org/wiki/Fedora_43_Mass_Rebuild

* Thu Jul 17 2025 Neal Gompa <ngompa@fedoraproject.org> - 2.21.1-1
- Update to 2.21.1
- Start tracking library soversions properly

* Thu Jul 10 2025 Neal Gompa <ngompa@fedoraproject.org> - 2.21.0-2
- Drop EGLStreams support

* Fri Jun 27 2025 Neal Gompa <ngompa@fedoraproject.org> - 2.21.0-1
- Rebase to 2.21.0

* Wed Apr 16 2025 Shawn W. Dunn <sfalken@cloverleaf-linux.org> - 2.20.2-1
- Update to 2.20.2

* Thu Mar 20 2025 Shawn W. Dunn <sfalken@cloverleaf-linux.org> - 2.20.1-1
- Update to 2.20.1

* Wed Mar 12 2025 Shawn W. Dunn <sfalken@cloverleaf-linux.org> - 2.20.0-1
- Update to 2.20.0

* Fri Feb 21 2025 Neal Gompa <ngompa@fedoraproject.org> - 2.19.3-3
- Backport fixes for LXQt Wayland

* Wed Jan 22 2025 Benjamin A. Beasley <code@musicinmybrain.net> - 2.19.3-2
- Rebuilt for gtest 1.15.2

* Mon Jan 20 2025 Neal Gompa <ngompa@fedoraproject.org> - 2.19.3-1
- Update to 2.19.3

* Fri Jan 17 2025 Fedora Release Engineering <releng@fedoraproject.org> - 2.19.2-2
- Rebuilt for https://fedoraproject.org/wiki/Fedora_42_Mass_Rebuild

* Tue Dec 03 2024 Neal Gompa <ngompa@fedoraproject.org> - 2.19.2-1
- Update to 2.19.2

* Mon Dec 02 2024 Neal Gompa <ngompa@fedoraproject.org> - 2.19.0-1
- Update to 2.19.0

* Fri Oct 25 2024 Orion Poplawski <orion@nwra.com> - 2.18.2-2
- Rebuild for yaml-cpp 0.8

* Fri Sep 27 2024 Neal Gompa <ngompa@fedoraproject.org> - 2.18.2-1
- Update to 2.18.2

* Thu Sep 26 2024 Neal Gompa <ngompa@fedoraproject.org> - 2.18.0-1
- Update to 2.18.0

* Thu Jul 18 2024 Fedora Release Engineering <releng@fedoraproject.org> - 2.17.0-2
- Rebuilt for https://fedoraproject.org/wiki/Fedora_41_Mass_Rebuild

* Wed May 15 2024 Neal Gompa <ngompa@fedoraproject.org> - 2.17.0-1
- Update to 2.17.0

* Wed Apr 10 2024 Neal Gompa <ngompa@fedoraproject.org> - 2.16.4-1
- Update to 2.16.4

* Tue Feb 27 2024 Neal Gompa <ngompa@fedoraproject.org> - 2.16.3-1
- Update to 2.16.3

* Thu Jan 25 2024 Fedora Release Engineering <releng@fedoraproject.org> - 2.15.0-5
- Rebuilt for https://fedoraproject.org/wiki/Fedora_40_Mass_Rebuild

* Sun Jan 21 2024 Fedora Release Engineering <releng@fedoraproject.org> - 2.15.0-4
- Rebuilt for https://fedoraproject.org/wiki/Fedora_40_Mass_Rebuild

* Wed Jan 17 2024 Jonathan Wakely <jwakely@redhat.com> - 2.15.0-3
- Rebuilt for Boost 1.83
- Add patch for missing headers needed with GCC 14

* Tue Oct 31 2023 Terje Rosten <terje.rosten@ntnu.no> - 2.15.0-2
- Rebuild for gtest 1.14.0

* Fri Sep 08 2023 Neal Gompa <ngompa@fedoraproject.org> - 2.15.0-1
- Update to 2.15.0

* Thu Jul 20 2023 Fedora Release Engineering <releng@fedoraproject.org> - 2.12.0-3
- Rebuilt for https://fedoraproject.org/wiki/Fedora_39_Mass_Rebuild

* Mon Feb 20 2023 Jonathan Wakely <jwakely@redhat.com> - 2.12.0-2
- Rebuilt for Boost 1.81

* Wed Feb 01 2023 Neal Gompa <ngompa@fedoraproject.org> - 2.12.0-1
- Update to 2.12.0
- Convert license identifiers to SPDX notation

* Tue Jan 24 2023 Benjamin A. Beasley <code@musicinmybrain.net> - 2.8.0-7
- Rebuilt for gtest 1.13.0 (close RHBZ#2163843)
- Patch for GCC 13

* Thu Jan 19 2023 Fedora Release Engineering <releng@fedoraproject.org> - 2.8.0-6
- Rebuilt for https://fedoraproject.org/wiki/Fedora_38_Mass_Rebuild

* Tue Nov 08 2022 Richard Shaw <hobbes1069@gmail.com> - 2.8.0-5
- Rebuild for yaml-cpp 0.7.0.

* Thu Jul 21 2022 Fedora Release Engineering <releng@fedoraproject.org> - 2.8.0-4
- Rebuilt for https://fedoraproject.org/wiki/Fedora_37_Mass_Rebuild

* Sun Jul 10 2022 Mamoru TASAKA <mtasaka@fedoraproject.org> - 2.8.0-3
- Rebuild for new gtest

* Tue Jun 28 2022 Benjamin A. Beasley <code@musicinmybrain.net> - 2.8.0-2
- Rebuilt for gtest 1.12.0 (close RHBZ#2101748)

* Tue May 24 2022 Neal Gompa <ngompa@fedoraproject.org> - 2.8.0-1
- Update to 2.8.0 (RH#2089779)

* Wed May 04 2022 Thomas Rodgers <trodgers@redhat.com> - 2.7.0-2
- Rebuilt for Boost 1.78

* Fri Feb 25 2022 Neal Gompa <ngompa@fedoraproject.org> - 2.7.0-1
- Update to 2.7.0 (RH#2058236)
- Backport fix for non-pch build
- Drop patches not needed for this release

* Thu Jan 20 2022 Fedora Release Engineering <releng@fedoraproject.org> - 2.6.0-4
- Rebuilt for https://fedoraproject.org/wiki/Fedora_36_Mass_Rebuild

* Mon Jan 03 2022 Neal Gompa <ngompa@fedoraproject.org> - 2.6.0-3
- Backport another fix for mir-devel FTI (RH#2036635)

* Tue Dec 21 2021 Neal Gompa <ngompa@fedoraproject.org> - 2.6.0-2
- Add patches to fix mir-devel FTI (RH#2034680)

* Tue Dec 21 2021 Neal Gompa <ngompa@fedoraproject.org> - 2.6.0-1
- Update to 2.6.0 (RH#1978675)

* Sun Nov 07 2021 Mamoru TASAKA <mtasaka@fedoraproject.org> - 2.4.0-6
- rebuild for new protobuf

* Tue Nov 02 2021 Mamoru TASAKA <mtasaka@fedoraproject.org> - 2.4.0-5
- rebuild against new liblttng-ust

* Tue Oct 26 2021 Adrian Reber <adrian@lisas.de> - 2.4.0-4
- Rebuilt for protobuf 3.18.1

* Fri Aug 06 2021 Jonathan Wakely <jwakely@redhat.com> - 2.4.0-3
- Rebuilt for Boost 1.76

* Thu Jul 22 2021 Fedora Release Engineering <releng@fedoraproject.org> - 2.4.0-2
- Rebuilt for https://fedoraproject.org/wiki/Fedora_35_Mass_Rebuild

* Thu Jun 24 2021 Neal Gompa <ngompa13@gmail.com> - 2.4.0-1
- Update to 2.4.0 (RH#1942812)

* Fri Jun 04 2021 Python Maint <python-maint@redhat.com> - 2.3.2-3
- Rebuilt for Python 3.10

* Tue Mar 30 2021 Jonathan Wakely <jwakely@redhat.com> - 2.3.2-2
- Rebuilt for removed libstdc++ symbol (#1937698)

* Thu Feb 11 2021 Neal Gompa <ngompa13@gmail.com> - 2.3.2-1
- Update to 2.3.2 (RH#1899510)
- Minor fixes to changelog entries

* Tue Jan 26 2021 Fedora Release Engineering <releng@fedoraproject.org> - 2.1.0-7
- Rebuilt for https://fedoraproject.org/wiki/Fedora_34_Mass_Rebuild

* Fri Jan 22 2021 Jonathan Wakely <jwakely@redhat.com> - 2.1.0-6
- Rebuilt for Boost 1.75

* Wed Jan 13 2021 Adrian Reber <adrian@lisas.de> - 2.1.0-5
- Rebuilt for protobuf 3.14

* Fri Dec 04 2020 Jeff Law <law@redhat.com> - 2.1.0-4
- Fix more missing #includes for gcc-11

* Fri Oct 30 2020 Jeff Law <law@redhat.com> - 2.1.0-3
- Fix another missing #include for gcc-11

* Mon Oct 19 2020 Jeff Law <law@redhat.com> - 2.1.0-2
- Fix missing #includes for gcc-11

* Sat Oct 03 2020 Neal Gompa <ngompa13@gmail.com> - 2.1.0-1
- Update to 2.1.0 (RH#1883290)

* Thu Sep 24 2020 Adrian Reber <adrian@lisas.de> - 2.0.0.0-3
- Rebuilt for protobuf 3.13

* Tue Jul 28 2020 Fedora Release Engineering <releng@fedoraproject.org> - 2.0.0.0-2
- Rebuilt for https://fedoraproject.org/wiki/Fedora_33_Mass_Rebuild

* Fri Jul 24 2020 Neal Gompa <ngompa13@gmail.com> - 2.0.0.0-1
- Rebase to 2.0.0.0 (RH#1860214)

* Sat Jul 18 2020 Neal Gompa <ngompa13@gmail.com> - 1.8.0-2
- Rebuilt for capnproto 0.8.0

* Sun Jul 12 2020 Neal Gompa <ngompa13@gmail.com> - 1.8.0-1
- Update to 1.8.0 (RH#1822993)

* Sun Jun 21 2020 Adrian Reber <adrian@lisas.de> - 1.7.1-3
- Rebuilt for protobuf 3.12

* Tue May 26 2020 Miro Hrončok <mhroncok@redhat.com> - 1.7.1-2
- Rebuilt for Python 3.9

* Wed Apr 01 2020 Neal Gompa <ngompa13@gmail.com> - 1.7.1-1
- Update to 1.7.1 (RH#1806678)
- Backport fixes from upstream to improve Mir functionality

* Mon Feb 17 2020 Neal Gompa <ngompa13@gmail.com> - 1.7.0-1
- Update to 1.7.0
- Backport fix from upstream to fix build with GCC 10 (RH#1799655)

* Wed Jan 29 2020 Fedora Release Engineering <releng@fedoraproject.org> - 1.6.0-2
- Rebuilt for https://fedoraproject.org/wiki/Fedora_32_Mass_Rebuild

* Thu Dec 05 2019 Neal Gompa <ngompa13@gmail.com> - 1.6.0-1
- Update to 1.6.0

* Fri Oct 18 2019 Richard Shaw <hobbes1069@gmail.com> - 1.5.0-2
- Rebuild for yaml-cpp 0.6.3.

* Fri Oct 11 2019 Neal Gompa <ngompa13@gmail.com> - 1.5.0-1
- Update to 1.5.0 (RH#1760820)

* Thu Oct 03 2019 Miro Hrončok <mhroncok@redhat.com> - 1.4.0-2
- Rebuilt for Python 3.8.0rc1 (#1748018)

* Tue Aug 27 2019 Neal Gompa <ngompa13@gmail.com> - 1.4.0-1
- Update to 1.4.0 (RH#1742690)

* Mon Aug 19 2019 Miro Hrončok <mhroncok@redhat.com> - 1.3.0-3
- Rebuilt for Python 3.8

* Thu Jul 25 2019 Fedora Release Engineering <releng@fedoraproject.org> - 1.3.0-2
- Rebuilt for https://fedoraproject.org/wiki/Fedora_31_Mass_Rebuild

* Sun Jul 14 2019 Neal Gompa <ngompa13@gmail.com> - 1.3.0-1
- Update to 1.3.0 (RH#1678585)

* Fri Feb 01 2019 Fedora Release Engineering <releng@fedoraproject.org> - 1.1.0-3
- Rebuilt for https://fedoraproject.org/wiki/Fedora_30_Mass_Rebuild

* Wed Jan 30 2019 Jonathan Wakely <jwakely@redhat.com> - 1.1.0-2
- Rebuilt for Boost 1.69

* Sat Dec 22 2018 Neal Gompa <ngompa13@gmail.com> - 1.1.0-1
- Update to 1.1.0

* Tue Dec 04 2018 Igor Gnatenko <ignatenkobrain@fedoraproject.org> - 1.0.0-3
- Rebuild for new protobuf

* Fri Sep 28 2018 Neal Gompa <ngompa13@gmail.com> - 1.0.0-2
- Add patch to correctly detect gtest using pkg-config

* Sun Sep 23 2018 Neal Gompa <ngompa13@gmail.com> - 1.0.0-1
- Update to 1.0.0

* Tue Sep 11 2018 Neal Gompa <ngompa13@gmail.com> - 0.32.1-2
- Rebuild for gtest 1.8.1

* Sun Aug 26 2018 Neal Gompa <ngompa13@gmail.com> - 0.32.1-1
- Update to 0.32.1 (RH#1570223)

* Fri Jul 13 2018 Fedora Release Engineering <releng@fedoraproject.org> - 0.31.1-3
- Rebuilt for https://fedoraproject.org/wiki/Fedora_29_Mass_Rebuild

* Tue Jun 19 2018 Miro Hrončok <mhroncok@redhat.com> - 0.31.1-2
- Rebuilt for Python 3.7

* Sat Mar 31 2018 Neal Gompa <ngompa13@gmail.com> - 0.31.1-1
- Update to 0.31.1 (RH#1562271)
- Drop upstreamed patch to fix disabling LTO for ppc64 builds

* Wed Mar 21 2018 Neal Gompa <ngompa13@gmail.com> - 0.31.0.1-1
- Update to 0.31.0.1 (RH#1558534)
- Drop conditionals and scriptlets for Fedora < 28
- Add patch to fix disabling LTO for ppc64 builds
- Drop upstreamed patch for mir-perf-framework

* Mon Feb 19 2018 Neal Gompa <ngompa13@gmail.com> - 0.30.0.1-1
- Update to 0.30.0.1 (RH#1546741)

* Sat Feb 17 2018 Neal Gompa <ngompa13@gmail.com> - 0.30.0-1
- Update to 0.30.0 (RH#1545646)
- Switch to build with ninja
- Add patch to fix versioning of mir-perf-framework
- Switch to macroized ldconfig scriptlets

* Thu Feb 08 2018 Fedora Release Engineering <releng@fedoraproject.org> - 0.29.0-3
- Rebuilt for https://fedoraproject.org/wiki/Fedora_28_Mass_Rebuild

* Fri Jan 05 2018 Igor Gnatenko <ignatenkobrain@fedoraproject.org> - 0.29.0-2
- Remove obsolete scriptlets

* Sun Dec 17 2017 Neal Gompa <ngompa13@gmail.com> - 0.29.0-1
- Update to 0.29.0 (RH#1526660)
- Enable building and shipping tests for Fedora 27+

* Mon Nov 20 2017 Neal Gompa <ngompa13@gmail.com> - 0.28.1-1
- Initial import into Fedora (RH#1513512)

* Sat Nov 18 2017 Neal Gompa <ngompa13@gmail.com> - 0.28.1-0.3
- Add scriptlets for updating icon cache to mir-demos
- Add hicolor-icon-theme dependency to mir-demos
- Validate the desktop file shipped in mir-demos
- Declare which subpackages own Mir library subdirectories

* Fri Nov 17 2017 Neal Gompa <ngompa13@gmail.com> - 0.28.1-0.2
- Add patch to fix building with libprotobuf 3.4.1

* Wed Nov 15 2017 Neal Gompa <ngompa13@gmail.com> - 0.28.1-0.1
- Rebase to 0.28.1
- Add patch to fix installing the perf framework
- Add patch to fix locating Google Mock for building Mir

* Sat Apr 15 2017 Neal Gompa <ngompa13@gmail.com> - 0.26.2-0.1
- Rebase to 0.26.2

* Wed Nov  9 2016 Neal Gompa <ngompa13@gmail.com> - 0.24.1-0.2
- Add patch to add missing xkbcommon Requires to mirclient.pc

* Mon Oct 31 2016 Neal Gompa <ngompa13@gmail.com> - 0.24.1-0.1
- Initial packaging
