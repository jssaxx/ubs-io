%bcond_without boostio
%bcond_without memstore

%define __os_install_post %{nil}
%define debug_package %{nil}
# openEuler appends the digest directory and binary RPM name for each subpackage.
%define __brp_digest_list %{_rpmconfigdir}/brp-digest-list %{buildroot}

Name:           ubs-io
Version:        1.0.0
Release:        12.oe2403sp4
Summary:        ubs-io: High-performance cache acceleration library
License:        MulanPSL-2.0
Vendor:         Huawei Technologies Co., Ltd.
Source0:        %{name}-%{version}.tar.gz
ExclusiveArch:  aarch64

BuildRequires:  gcc gcc-c++ make cmake dos2unix
BuildRequires:  openEuler-rpm-config digest-list-tools
%if %{with boostio}
BuildRequires:  librados-devel libaio-devel
%endif
BuildRequires:  openssl-devel
BuildRequires:  libboundscheck ubs-comm-devel
BuildRequires:  libzookeeper-mt-devel
Recommends:     %{name}-boostio = %{version}-%{release}

%description
ubs-io contains high-performance cache acceleration components.

%if %{with boostio}
%package boostio
Summary:        BoostIO runtime for ubs-io
Requires:       libboundscheck ubs-comm-lib openssl-libs libzookeeper-mt2

%description boostio
Contains BoostIO runtime binaries, libraries, and configuration.

%package boostio-test-tools
Summary:        BoostIO test tools and benchmarks for ubs-io
Requires:       %{name}-boostio = %{version}-%{release}

%description boostio-test-tools
This package contains BoostIO test tools, binaries, and configurations for ubs-io.

%package boostio-devel
Summary:        BoostIO development headers and static libraries for ubs-io
Requires:       %{name}-boostio = %{version}-%{release}

%description boostio-devel
Contains BoostIO header files and development resources for ubs-io.
%endif

%if %{with memstore}
%package memstore
Summary:        MMS memstore runtime for ubs-io
Requires:       openssl-libs ubs-comm-lib libzookeeper-mt2

%description memstore
Contains MMS memstore binaries, shared libraries, and configuration.

%package memstore-devel
Summary:        MMS memstore development headers and static libraries for ubs-io
Requires:       %{name}-memstore = %{version}-%{release}

%description memstore-devel
Contains MMS memstore header files and development resources for ubs-io.
%endif

%prep
%setup -q -n %{name}-%{version}

%build
%if %{with boostio}
(cd ubsio-boostio && dos2unix build.sh && bash build.sh -t release --cli)
%endif
%if %{with memstore}
(cd ubsio-memstore && dos2unix build.sh && bash build.sh -t release --cli)
%endif

%install
bin="%{buildroot}%{_bindir}"
lib="%{buildroot}%{_libdir}"
inc="%{buildroot}%{_includedir}"
conf="%{buildroot}%{_sysconfdir}"
install -d "$bin" "$lib"

%if %{with boostio}
core=ubsio-boostio/dist/boostio
tools=ubsio-boostio/dist/test_tools
install -d -m 0755 "$inc/boostio"
install -d -m 0750 "$conf/boostio" "$bin/boostio" "$lib/boostio" \
    "$bin/boostio/test_tools" "$lib/boostio/test_tools"
install -m 0550 "$core/bin/bio_daemon" "$bin/"
install -m 0550 "$core/lib/libbio_sdk.so.1.0.0" "$core/lib/libbio_server.so" \
    "$core/lib/libbio_interceptor_server.so" "$core/lib/libock_interceptor.so" \
    "$core/lib/libock_iofwd_proxy.so" "$lib/"
cp -a "$core/lib/libbio_sdk.so.1" "$core/lib/libbio_sdk.so" "$lib/"
install -m 0400 "$core/lib/libbio_sdk.a" "$lib/"
install -m 0400 "$core/include/bio_c.h" "$inc/boostio/"
install -m 0640 "$core/conf/bio.conf" "$tools/conf/bio_sdk_test.conf" "$conf/boostio/"
install -m 0550 "$tools/bin/bio_console" "$bin/boostio/test_tools/"
install -m 0550 "$tools/lib/libsdk_diagnose.so" "$tools/lib/libserver_diagnose.so" \
    "$lib/boostio/test_tools/"
%endif

%if %{with memstore}
mms=ubsio-memstore/output/mmscore
install -d -m 0755 "$inc/mms"
install -d -m 0750 "$conf/mms"
install -m 0550 "$mms/bin/mmsd" "$mms/bin/cli_client" "$mms/bin/cli_server" \
    "$mms/bin/mms_console" "$bin/"
install -m 0550 "$mms/lib/libmms_client.so" "$mms/lib/libmms_server.so" \
    "$mms/lib/libcli_agent.so" "$mms/lib/libclient_diagnose.so" "$mms/lib/libserver_diagnose.so" "$lib/"
install -m 0400 "$mms/include/mms_c.h" "$inc/mms/"
install -m 0640 "$mms/conf/mms.conf" "$conf/mms/"
%endif

%if %{with boostio}
%post boostio -p /sbin/ldconfig
%postun boostio -p /sbin/ldconfig

%files
%defattr(-,root,root,-)

%files boostio
%defattr(-,root,root,-)
%{_libdir}/libbio_sdk.so.1
%{_libdir}/libbio_sdk.so.1.0.0
%{_libdir}/libbio_server.so
%{_libdir}/libbio_interceptor_server.so
%{_libdir}/libock_interceptor.so
%{_libdir}/libock_iofwd_proxy.so
%{_bindir}/bio_daemon
%attr(750,root,root) %dir %{_sysconfdir}/boostio
%config(noreplace) %attr(640,root,root) %{_sysconfdir}/boostio/bio.conf

%files boostio-test-tools
%defattr(-,root,root,-)
%attr(750,root,root) %dir %{_libdir}/boostio
%attr(750,root,root) %dir %{_bindir}/boostio
%attr(750,root,root) %dir %{_libdir}/boostio/test_tools
%attr(750,root,root) %dir %{_bindir}/boostio/test_tools
%{_libdir}/boostio/test_tools/*
%{_bindir}/boostio/test_tools/bio_console
%config(noreplace) %attr(640,root,root) %{_sysconfdir}/boostio/bio_sdk_test.conf

%files boostio-devel
%defattr(-,root,root,-)
%{_includedir}/boostio/
%{_libdir}/libbio_sdk.so
%{_libdir}/libbio_sdk.a
%endif

%if %{with memstore}
%post memstore -p /sbin/ldconfig
%postun memstore -p /sbin/ldconfig

%files memstore
%defattr(-,root,root,-)
%{_bindir}/mmsd
%{_bindir}/cli_client
%{_bindir}/cli_server
%{_bindir}/mms_console
%{_libdir}/libmms_client.so
%{_libdir}/libmms_server.so
%{_libdir}/libcli_agent.so
%{_libdir}/libclient_diagnose.so
%{_libdir}/libserver_diagnose.so
%attr(750,root,root) %dir %{_sysconfdir}/mms
%config(noreplace) %attr(640,root,root) %{_sysconfdir}/mms/mms.conf

%files memstore-devel
%defattr(-,root,root,-)
%{_includedir}/mms/
%endif
