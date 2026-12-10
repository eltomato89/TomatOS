#!/bin/sh
# ============================================================================
#  TomatOS -- make sure mformat can reserve as many sectors as the image needs
#
#  Usage:  tools/docker/mtools.sh [RESERVED_SECTORS]
#
#  The boot image is one FAT16 volume whose reserved sectors hold the boot
#  chain, the kernel and the boot modules, so the Makefile formats it with
#  "mformat -R <RESERVED_SECTORS from boot/layout.inc>" -- a number in the
#  thousands. mtools 4.0.43, which Ubuntu 24.04 ships, parses -R into an
#  8-bit field and refuses anything above 255; 4.0.48 and later are fine.
#
#  With a sector count, the installed mformat is asked first -- a throwaway
#  image with the Makefile's own geometry -- and if it copes, nothing is
#  changed. Without one (the Dockerfile, which has no boot/layout.inc to read
#  it from), or when the installed one fails, the pinned release below is
#  built from source and installed into /usr/local.
#
#  Shared by tools/docker/Dockerfile and .github/workflows/build.yml so that
#  the version and its checksum are written down once.
# ============================================================================
set -eu

# Pinned by version and by checksum. The SHA-256 is of the GNU release
# tarball whose detached signature (mtools-4.0.49.tar.gz.sig) verified good
# against the maintainer's key in https://ftp.gnu.org/gnu/gnu-keyring.gpg
# (Alain Knaff, 51A2 3D9D 7C4D F41A A48F  A893 E99C F553 7790 B839) when it
# was pinned; from then on the checksum is what is trusted.
MTOOLS_VERSION=4.0.49
MTOOLS_SHA256=10cd1111da87bf2400a380c1639a6cba8bfb937a24f9c51f5f88d393ae5f6f76
MTOOLS_URL="https://ftp.gnu.org/gnu/mtools/mtools-${MTOOLS_VERSION}.tar.gz"
PREFIX="${PREFIX:-/usr/local}"

reserved="${1:-}"

if [ -n "$reserved" ] && command -v mformat >/dev/null 2>&1; then
	probe="$(mktemp -d)/probe.img"
	if MTOOLS_SKIP_CHECK=1 mformat -C -i "$probe" \
	     -t 65 -h 16 -s 63 -c 4 -H 0 -m 0xf8 -R "$reserved" -v TOMATOS :: \
	     2>/dev/null; then
		echo "$(mformat --version | head -1) accepts -R $reserved, using it."
		rm -rf "$(dirname "$probe")"
		exit 0
	fi
	rm -rf "$(dirname "$probe")"
	echo "$(mformat --version | head -1) cannot reserve $reserved sectors."
fi

echo "Building mtools ${MTOOLS_VERSION} from source into ${PREFIX}."

# Root in the Dockerfile, a sudo-capable user on the CI runner.
SUDO=""
if [ "$(id -u)" != 0 ]; then SUDO=sudo; fi

work="$(mktemp -d)"
cd "$work"
curl -fsSL --retry 2 --connect-timeout 20 -A tomatos-build \
     -o "mtools-${MTOOLS_VERSION}.tar.gz" "$MTOOLS_URL"
echo "${MTOOLS_SHA256}  mtools-${MTOOLS_VERSION}.tar.gz" | sha256sum -c -
tar xzf "mtools-${MTOOLS_VERSION}.tar.gz"
cd "mtools-${MTOOLS_VERSION}"

# Quiet unless it goes wrong, and then loud: mtools compiles with a dozen
# unused-result warnings that are none of this project's business, and
# burying a real error among them would be worse than the warnings.
if ! { ./configure --prefix="$PREFIX" \
       && make -j"$(nproc)" \
       && $SUDO make install ; } > mtools-build.log 2>&1; then
	echo "Building mtools failed. The last 60 lines:"
	tail -60 mtools-build.log
	exit 1
fi

cd /
rm -rf "$work"
"$PREFIX/bin/mformat" --version | head -1
