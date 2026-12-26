Name:       harbour-unplayer
Version:    2.3.0
Release:    1
Summary:    Simple music player for Sailfish OS
Group:      Applications/Music
License:    GPLv3
URL:        https://github.com/kan-ibal/harbour-unplayer/

Source0:    %{name}-%{version}.tar.gz

Requires:      sailfish-version >= 5.1
Requires:      sailfishsilica-qt5
BuildRequires: pkgconfig(Qt5Concurrent)
BuildRequires: pkgconfig(Qt5DBus)
BuildRequires: pkgconfig(Qt5Multimedia)
BuildRequires: pkgconfig(Qt5Network)
BuildRequires: pkgconfig(Qt5Quick)
BuildRequires: pkgconfig(Qt5Sql)
BuildRequires: pkgconfig(sailfishapp)
BuildRequires: pkgconfig(nemonotifications-qt5)
BuildRequires: cmake
BuildRequires: desktop-file-utils

BuildRequires: pkgconfig(mpris-qt5)
BuildRequires: pkgconfig(taglib)

# TagLib dependencies
BuildRequires: pkgconfig(zlib)
BuildRequires: boost-devel

# >> macros
%define		_binary_payload		w9.gzdio
%define		_source_payload		w9.gzdio


%define __provides_exclude mimehandler

%global debug 0

%global harbour ON
#%%global harbour OFF

%if "%{harbour}" == "ON"
%global __requires_exclude ^libtag[.]so.*$
%global __provides_exclude_from ^%{_datadir}/%{name}/lib/.*$
%endif

%global build_directory %{_builddir}/build-%{_target}-%(version | awk '{print $3}')

%define patch_if_needed() \
%if 0%(patch -p0 -R --dry-run --force --fuzz=2 --input=%{P:%1} > /dev/null 2>&1; echo $?) != 0 \
%patch%1 \
%endif

%global apply_patches %{lua: \
for i, s in ipairs(patches) do \
    print(rpm.expand("%patch_if_needed "..(i - 1))) \
end \
}
# << macros

%description
%{summary}


%prep
%setup -q
%apply_patches

%build
# Enable -O0 for debug builds
# This also requires disabling _FORTIFY_SOURCE
%if %{debug}
    export CFLAGS="${CFLAGS:-%optflags} -O0 -Wp,-U_FORTIFY_SOURCE"
    export CXXFLAGS="${CXXFLAGS:-%optflags} -O0 -Wp,-U_FORTIFY_SOURCE"
%endif

if [ -f CMakeLists.txt ]; then
    src_dir="$(pwd)"
    mkdir -p %{build_directory}
    cd %{build_directory}
    %cmake "$src_dir" \
        -DHARBOUR=%{harbour} \
        -DQTMPRIS_STATIC=ON \
        -DTAGLIB_STATIC=ON \
        -DCMAKE_SKIP_RPATH=OFF \
        -DCMAKE_SKIP_INSTALL_RPATH=OFF
else
    %cmake . \
        -DHARBOUR=%{harbour} \
        -DQTMPRIS_STATIC=ON \
        -DTAGLIB_STATIC=ON \
        -DCMAKE_SKIP_RPATH=OFF \
        -DCMAKE_SKIP_INSTALL_RPATH=OFF
fi
%make_build

%install
if [ -d %{build_directory} ]; then
    cd %{build_directory}
fi
%make_install
%if "%{harbour}" == "ON"
taglib_libdir="$(pkg-config --variable=libdir taglib)"
if [ -e "${taglib_libdir}/libtag.so.1" ]; then
    install -Dpm 0755 "${taglib_libdir}/libtag.so.1" "%{buildroot}%{_datadir}/%{name}/lib/libtag.so.1"
else
    soname="$(objdump -p "%{buildroot}%{_bindir}/%{name}" | awk '/NEEDED.*libtag\.so/{print $2; exit}')"
    if [ -n "${soname}" ] && [ -e "${taglib_libdir}/${soname}" ]; then
        install -Dpm 0755 "${taglib_libdir}/${soname}" "%{buildroot}%{_datadir}/%{name}/lib/${soname}"
    fi
fi
%endif
desktop-file-validate %{buildroot}/%{_datadir}/applications/%{name}.desktop

%files
%{_bindir}/%{name}
%{_datadir}/%{name}
%{_datadir}/applications/%{name}.desktop
%{_datadir}/icons/hicolor/*/apps/%{name}.*
