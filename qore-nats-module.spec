# Copyright (C) 2026 Qore Technologies, s.r.o.
# SPDX-License-Identifier: MIT
# Use the pinned source epoch for RPM headers and installed file timestamps.
%global source_date_epoch_from_changelog 1
%global use_source_date_epoch_as_buildtime 1
%if v"%{rpmversion}" >= v"4.20"
%global build_mtime_policy clamp_to_source_date_epoch
%else
%global clamp_mtime_to_source_date_epoch 1
%endif
%bcond_without tests
%bcond_without docs
Name: qore-nats-module
Version: 1.1.0
Release: 1%{?dist}
Summary: NATS messaging, JetStream and key-value providers for Qore
License: MIT
URL: https://github.com/qoretechnologies/module-nats
Source0: %{name}-%{version}.tar.xz
%global _find_debuginfo_dwz_opts %{nil}
BuildRequires: cmake >= 3.21
BuildRequires: make
BuildRequires: gcc-c++
BuildRequires: pkgconfig(libnats) >= 3.12.0
BuildRequires: nats.c-devel(qore-module-fixes)%{?_isa} = 1
%if %{with tests}
BuildRequires: qore-misc-tools >= 3.0.0~
BuildRequires: nats-server
%endif
BuildRequires: python3
BuildRequires: qore-devel >= 3.0.0~
BuildRequires: qore-rpm-macros >= 3.0.0~
%if %{with docs}
BuildRequires: doxygen
%if 0%{?suse_version}
BuildRequires: util-linux
%else
BuildRequires: util-linux-core
%endif
%endif
Requires: nats.c(qore-module-fixes)%{?_isa} = 1
%{?qore_enable_aot_post}

%description
Native NATS bindings and source/compiled user modules (NatsUtil,
NatsDataProvider and NatsJetStreamDataProvider) for messaging, JetStream
streams/consumers and key-value storage, together with runtime JSON API
metadata and translations.

%if %{with docs}
%package doc
Summary: NATS module reference documentation and examples
BuildArch: noarch
%description doc
API references and examples for Qore's native NATS messaging and data provider
modules.
%endif

%prep
%autosetup
%build
%{?set_build_flags}
. %{_rpmconfigdir}/qore/module-env.sh
qore_set_source_prefix_maps "%{qore_debug_source_dir}"
cmake -S . -B build -G 'Unix Makefiles' \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE=-DNDEBUG \
  -DCMAKE_INSTALL_PREFIX=%{_prefix} -DCMAKE_INSTALL_LIBDIR=%{_lib} \
  -DCMAKE_SKIP_RPATH=ON -DCMAKE_IGNORE_PREFIX_PATH=/usr/local \
  -DNATS_USE_BUNDLED=OFF -DNATS_SYSTEM_LIBRARY_VERIFIES_HOSTS=ON \
  -DQore_DIR=%{_libdir}/cmake/Qore -DQORE_EXECUTABLE=/usr/bin/qore \
  -DQORE_QPP_EXECUTABLE=/usr/bin/qpp -DQORE_QCC_EXECUTABLE=/usr/bin/qcc \
  -DQORE_BUILD_AOT_MODULES=ON -DQORE_AOT_LINK_SOURCE_MODULES=OFF \
  -DQORE_MODULE_DIR_FOR_DOCS:STRING="$QORE_MODULE_DIR:$PWD/qlib" \
  -DQORE_QM_METADATA_ENV:STRING="QORE_MODULE_DIR=$QORE_MODULE_DIR:$PWD/qlib;QORE_MODULE_DIR_ONLY=1;QORE_INCLUDE_DIR=;LD_LIBRARY_PATH=" \
  -DCMAKE_DISABLE_FIND_PACKAGE_Doxygen=%{!?with_docs:ON}%{?with_docs:OFF}
cmake --build build -- %{?_smp_mflags}
%if %{with docs}
for doxyfile in build/Doxyfile.final build/doxygen/Doxyfile.*; do
  test -f "$doxyfile" || continue
  printf "\nWARN_AS_ERROR = FAIL_ON_WARNINGS\n" >> "$doxyfile"
done
cmake --build build --target docs -- %{?_smp_mflags}
%endif
%install
DESTDIR=%{buildroot} cmake --install build
%qore_install_aot_sources qlib
find %{buildroot}%{_libdir}/qore-modules -type f -name '*.qmod' -exec chmod 755 {} +
%if %{with docs}
install -d %{buildroot}%{_docdir}/%{name}-doc
cp -a build/docs %{buildroot}%{_docdir}/%{name}-doc/
install -d %{buildroot}%{_docdir}/%{name}-doc/examples/test
install -m644 test/*.qtest test/NatsTestServer.qm %{buildroot}%{_docdir}/%{name}-doc/examples/test/
hardlink -t -O %{buildroot}%{_docdir}/%{name}-doc
%endif
%check
%if %{with tests}
. %{_rpmconfigdir}/qore/module-env.sh
export PATH="/usr/bin:/bin:/usr/sbin:/sbin:$PATH"
for test in test/*.qtest; do
  timeout 600 /usr/bin/qore -b --enable-debug \
    -l "$PWD/build/nats-api-$(/usr/bin/qore --latest-module-api).qmod" \
    -l "$PWD/build/qlib-qmod/NatsUtil/NatsUtil.qmod" \
    -l "$PWD/build/qlib-qmod/NatsDataProvider/NatsDataProvider.qmod" \
    -l "$PWD/build/qlib-qmod/NatsJetStreamDataProvider/NatsJetStreamDataProvider.qmod" \
    "$test" -v
done
qore-data-provider-i18n --no-color --check-source-tree --require-standard-locales \
  --require-complete-locales --output "$PWD/qlib"
%endif
%files
%license COPYING.MIT
%doc README.md
%{_libdir}/qore-modules/nats-api-*.qmod
%{_libdir}/qore-modules/NatsUtil/
%{_datadir}/qore-modules/NatsUtil/
%{_libdir}/qore-modules/NatsDataProvider/
%{_datadir}/qore-modules/NatsDataProvider/
%{_libdir}/qore-modules/NatsJetStreamDataProvider/
%{_datadir}/qore-modules/NatsJetStreamDataProvider/
%dir %{_datadir}/qore/metadata/nats
%{_datadir}/qore/metadata/nats/*.meta.json
%{_datadir}/qore/i18n/
%if %{with docs}
%files doc
%license COPYING.MIT
%doc %{_docdir}/%{name}-doc/
%endif
%changelog
* Fri Dec 18 2026 David Nichols <david@qore.org> - 1.1.0-1
- Add RPM packaging for native NATS bindings, compiled/source user modules, runtime JSON API metadata, translations and offline broker tests.
