TD_PACKAGE_VERSION?=	0.1.0-dev
TD_OUTPUT_DIR?=	build
TD_TARBALL?=

RECIPEDIR:=	${.PARSEDIR}
WORKDIR=	${.CURDIR}/build/pkg-freebsd
BUILDDIR=	${WORKDIR}/meson
STAGEDIR=	${WORKDIR}/stage
METADIR=	${WORKDIR}/metadata
PREFIX=		/usr/local
RUNTIME_DEPS=	fcitx5 fcitx5-qt6 qt6-base utf8proc

.PHONY: all build check stage package

all: package

build:
	@if [ ! -f "${BUILDDIR}/build.ninja" ]; then \
		meson setup "${BUILDDIR}" --prefix=${PREFIX} --libdir=lib \
			-Dfcitx5=enabled -Ddictionary_gui=enabled -Debpf=disabled; \
	fi
	meson compile -C "${BUILDDIR}"

check: build
	meson test -C "${BUILDDIR}" --print-errorlogs

stage: check
	rm -rf "${STAGEDIR}"
	meson install -C "${BUILDDIR}" --no-rebuild --destdir "${STAGEDIR}"
	test -s "${STAGEDIR}${PREFIX}/lib/fcitx5/libtrongdong.so"
	test -s "${STAGEDIR}${PREFIX}/lib/fcitx5/qt6/libtrongdong-dictionary.so"
	test ! -e "${STAGEDIR}${PREFIX}/bin/trongdongd"
	FCITX_ADDON_DIRS="${STAGEDIR}${PREFIX}/lib/fcitx5" \
		FCITX_DATA_DIRS="${STAGEDIR}${PREFIX}/share/fcitx5" \
		tests/run-smoke.sh "${BUILDDIR}/addon-smoke" --discover

package: stage
	mkdir -p "${METADIR}" "${TD_OUTPUT_DIR}"
	@set -eu; { \
		cat "${RECIPEDIR}/manifest.ucl"; \
		version=${TD_PACKAGE_VERSION:Q}; \
		printf '%s\n' "$$version" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+(-[A-Za-z0-9-]+(\.[A-Za-z0-9-]+)*)?$$'; \
		base=$${version%%-*}; \
		if [ "$$base" != "$$version" ]; then \
			suffix=$$(printf '%s' "$${version#*-}" | tr '-' '.'); \
			case "$$suffix" in \
				[0-9]*) suffix="pre.$$suffix";; \
			esac; \
			version="$$base.$$suffix"; \
		fi; \
		printf 'version: "%s"\ndeps: {\n' "$$version"; \
		for dep in ${RUNTIME_DEPS}; do \
			pkg query '"%n": { origin: "%o", version: "%v" }' "$$dep"; \
		done; \
		printf '}\n'; \
	} > "${METADIR}/+MANIFEST"
	@cd "${STAGEDIR}" && find usr -type f -o -type l | LC_ALL=C sort | \
		sed 's|^|/|' > "${METADIR}/pkg-plist"
	pkg create -m "${METADIR}" -p "${METADIR}/pkg-plist" \
		-r "${STAGEDIR}" -o "${TD_OUTPUT_DIR}"
.if !empty(TD_TARBALL)
	tar -C "${STAGEDIR}" -czf "${TD_TARBALL}" usr
.endif
