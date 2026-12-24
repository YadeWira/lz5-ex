# lz5.spec - RPM spec for the LZ5 1.5.x maintenance line
#
# Build with:  rpmbuild -ba lz5.spec
#
# Produces three packages, matching the split upstream distros use:
#   lz5        the command line tool        (GPLv2)
#   liblz5     the shared library            (BSD)
#   liblz5-devel  headers + pkg-config       (BSD)

Name:           lz5
Version:        1.5.8
Release:        1%{?dist}
Summary:        Fast and efficient LZ5 compression library

License:        BSD and GPLv2
URL:            https://github.com/lz4/lz5
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  make

%description
LZ5 is a lossless data compressor built around a very fast, small core and a
complementary high-compression variant. This package is the maintenance line
based on the last 1.5.x release.

%package liblz5
Summary:        Fast and efficient LZ5 compression library
License:        BSD
%description liblz5
The shared library implementing the LZ5 block and frame APIs.

%package liblz5-devel
Summary:        Development files for liblz5
Requires:       liblz5 = %{version}-%{release}
License:        BSD
%description liblz5-devel
Headers, static library and the liblz5.pc pkg-config file.

%prep
%setup -q

%build
make lib
make -C programs lz5

%install
rm -rf %{buildroot}
make lib DESTDIR=%{buildroot} PREFIX=/usr install
make -C programs DESTDIR=%{buildroot} PREFIX=/usr install

%files
%license COPYING.programs
%doc README.md NEWS lz5_Block_format.md lz5_Frame_format.md
%{_bindir}/lz5
%{_bindir}/lz5cat
%{_bindir}/unlz5
%{_mandir}/man1/lz5.1*
%{_mandir}/man1/lz5cat.1*
%{_mandir}/man1/unlz5.1*

%files liblz5
%license LICENSE.lib
%{_libdir}/liblz5.so.*

%files liblz5-devel
%license LICENSE.lib
%{_libdir}/liblz5.so
%{_libdir}/liblz5.a
%{_libdir}/pkgconfig/liblz5.pc
%{_includedir}/lz5*.h

%changelog
* Wed Dec 23 2026 LZ5 maintainers <lz5@example.org> - 1.5.8-1
- Fix a crash of the level 0 compressor on 32-bit builds with input below the
  4 MB address. Format, API and compressed bytes unchanged. See NEWS.
* Wed Dec 23 2026 LZ5 maintainers <lz5@example.org> - 1.5.7-1
- Correctness and safety release: `t` never writes, decode limits on every frame,
  offset 0 and bad frame headers rejected, skippable frames as a loop, atomic
  no-replace writes with the mode kept, c-ex v0.19 presentation. Format, API and
  compressed bytes unchanged. See NEWS.
* Thu Dec 03 2026 LZ5 maintainers <lz5@example.org> - 1.5.6-1
- Command-line release: common c-ex commands (a, x, t, list, info, bench,
  selftest), atomic writes, refusal to write over the input, verification
  before publishing. Format, API and compressed bytes unchanged. See NEWS.
* Sun Nov 08 2026 LZ5 maintainers <lz5@example.org> - 1.5.5-1
- Performance release: levels 0-3 compress 2% to 7% faster with byte-identical
  output, and x86 builds keep branches within 32-byte boundaries (Intel JCC
  erratum). See NEWS.

* Fri Oct 30 2026 LZ5 maintainers <lz5@example.org> - 1.5.4-1
- Maintenance release: LZ5F context reuse and error paths, lz5 -m/-b without
  files, skippable frames from a pipe. See NEWS.

* Sat Oct 17 2026 LZ5 maintainers <lz5@example.org> - 1.5.3-1
- Maintenance release: lz5frame.c stored blocks with MSVC x64, lz5 -t on
  non-lz5 files and the 'null' output fixed; release binaries. See NEWS.

* Fri Oct 09 2026 LZ5 maintainers <lz5@example.org> - 1.5.2-1
- Maintenance release: levels 2-4 retuned for mixed data (2 and 3 back on LZ5
  1.5.0's parameters), faster levels 4-5. See NEWS.

* Mon Sep 28 2026 LZ5 maintainers <lz5@example.org> - 1.5.1-1
- Maintenance release of the 1.5.x line. See the NEWS file for the full list
  of fixes; the notable ones are the uninitialised high-compression tables and
  the out-of-bounds access on compression levels 1-3.
