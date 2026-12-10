#!/bin/sh
#
# TomatOS - build newlib, the C library of the "newlib" flavoured programs
#
#     tools/build-newlib.sh          (run by make; see mk/newlib.mk)
#
# Reads from the environment, all of them set by mk/newlib.mk:
#
#     NEWLIB_VERSION    the release, e.g. 4.6.0.20260123
#     NEWLIB_SHA256     the SHA-256 of its tarball, checked before unpacking
#     NEWLIB_DIR        where everything goes, normally build/newlib
#     NEWLIB_TARBALL    optional: a tarball already on disk, for a machine
#                       without network. It is checked against the same
#                       SHA-256 as a download would be.
#     CC                the host compiler, used with -m32 (default gcc)
#
# and leaves the library in $NEWLIB_DIR/install/i686-elf/{include,lib}.
#
# ---------------------------------------------------------------------------
# WHY A SCRIPT, AND WHY IT DECIDES BY CONTENT RATHER THAN BY TIMESTAMP
# ---------------------------------------------------------------------------
# newlib is somebody else's autoconf tree: a configure run and a make in its
# own object directory, half a minute of compiling, and a download in front
# of it. None of that belongs in a Makefile recipe. More importantly, make's
# question -- "is the output older than its inputs?" -- is the wrong one here.
# CI restores build/newlib/install from a cache onto a fresh checkout, where
# every file in the repository is newer than anything restored, so a
# timestamp rule would rebuild newlib on every single run and the cache would
# be decoration.
#
# So this script answers the question itself, from what the library is MADE
# OF: the release and its checksum, the configure options, the compiler flags
# and the exact compiler. Those are written into $NEWLIB_DIR/install/
# TOMATOS-KEY after a successful build. When the key it would write now is
# the key already there, the library is the library that would be built, and
# the script exits without touching a file -- which also means make sees no
# newer timestamp and relinks nothing. mk/newlib.mk runs it unconditionally
# for exactly that reason. Anything else, and the old install is thrown away
# and rebuilt from scratch: there is no incremental newlib build, because a
# half-updated C library is not worth the half a minute it would save.
#
# The key file is written LAST. A build that dies partway leaves no key, so
# the next run starts over instead of trusting what is there.
# ---------------------------------------------------------------------------

set -eu

: "${NEWLIB_VERSION:?set by mk/newlib.mk}"
: "${NEWLIB_SHA256:?set by mk/newlib.mk}"
: "${NEWLIB_DIR:=build/newlib}"
: "${NEWLIB_TARBALL:=}"
: "${CC:=gcc}"

die() {
	printf '\nERROR: %s\n\n' "$1" >&2
	exit 1
}

# Absolute, because configure runs in a directory of its own and every path
# handed to it must still mean the same thing from there.
mkdir -p "$NEWLIB_DIR"
NEWLIB_DIR=$(cd "$NEWLIB_DIR" && pwd)

INSTALL="$NEWLIB_DIR/install"
SRC="$NEWLIB_DIR/src"
OBJ="$NEWLIB_DIR/obj"
DIST="$NEWLIB_DIR/dist"
LOG="$NEWLIB_DIR/build.log"
KEYFILE="$INSTALL/TOMATOS-KEY"

TARNAME="newlib-$NEWLIB_VERSION.tar.gz"

# Where the release comes from. Sourceware is newlib's home; kernel.org
# mirrors the same directory and is there for the day sourceware is not.
# Both serve the identical file, and either is only believed after the
# checksum below agrees.
URLS="https://sourceware.org/pub/newlib/$TARNAME
https://mirrors.kernel.org/sourceware/newlib/$TARNAME"

# ---------------------------------------------------------------------------
# How newlib is configured. third_party/newlib/TOMATOS.txt has the reasons;
# the short version of each is here.
# ---------------------------------------------------------------------------
#
# i686-elf is newlib's generic, operating-system-less 32-bit x86 target: the
# C library proper and the maths library, and not one system call. Those are
# ours, in user/lib/tomatos (libtomatos.a): _read, _write, _sbrk and the rest
# of the names newlib's reentrant wrappers call.
#
#   --disable-newlib-supplied-syscalls  no stubs of newlib's own to collide
#                                       with libtomatos.a
#   --enable-newlib-io-long-long        %lld in printf and scanf
#   --enable-newlib-io-c99-formats      %zu, %hhd, %td, %j...
#   --disable-newlib-multithread        TomatOS programs have one thread;
#                                       without this every stdio call takes a
#                                       lock that is a function call to an
#                                       empty stub
#   --disable-multilib                  one library, for -m32 -msse2
#   MAKEINFO=true                       no documentation, and no texinfo
#                                       needed to not build it
CONFIGURE_ARGS="--target=i686-elf
--disable-multilib
--disable-newlib-supplied-syscalls
--enable-newlib-io-long-long
--enable-newlib-io-c99-formats
--disable-newlib-multithread"

# There is no i686-elf cross compiler, and none is needed: the host's own GCC
# with -m32 produces exactly the objects one would, as long as nothing of the
# HOST's C library sneaks in. Two things would, and both are switched off:
#
#   -nostdinc -idirafter <GCC's include directory>
#       GCC on Linux pre-includes glibc's /usr/include/stdc-predef.h into
#       every file. A build without this was checked, and that was the only
#       glibc header that reached newlib -- but it reached all 1075 files that
#       have a dependency record, and it defines __STDC_ISO_10646__ and
#       friends on glibc's behalf. -nostdinc drops /usr/include and the
#       pre-include with it; newlib's own headers come in through the
#       -isystem options its build adds, and GCC's directory goes back in
#       LAST for what only the compiler has: stddef.h, stdarg.h, float.h,
#       and the limits.h that newlib's own limits.h chains to.
#
#   -U__linux__ -U__linux -Ulinux -U__gnu_linux__ -U__unix__ -U__unix -Uunix
#       The host GCC announces a Linux target, and newlib believes it:
#       sys/config.h then switches on __DYNAMIC_REENT__ (errno through a
#       function call) and __LARGE64_FILES (stdio wired to __sseek64 and
#       friends from a stdio64 directory that i686-elf does not build, so
#       the first printf fails to link), and machine/setjmp.h picks a
#       different jmp_buf. Undefined, the predefined macros are what a real
#       i686-elf GCC has -- the configuration newlib's i686-elf target is
#       written for. The programs are compiled with the same list (see
#       NEWLIB_USER_CFLAGS in mk/newlib.mk), so the library and the code
#       calling it agree on every structure.
#
#   -fno-stack-protector -U_FORTIFY_SOURCE -fcf-protection=none
#   -fno-stack-clash-protection
#       Ubuntu's GCC turns all four on by default. The stack protector reads
#       its canary from %gs:0x14, glibc's thread pointer, and TomatOS has no
#       %gs segment for a program -- every protected function would fault on
#       entry. The others want a run time (fortify's __*_chk functions) or a
#       CPU feature (CET) TomatOS does not provide, and are off so that what
#       comes out is the same whichever distribution's GCC built it.
#
#   -msse2 -mfpmath=sse
#       The user programs' floating point model (see USER_CFLAGS in the
#       Makefile): double in SSE2 registers, long double on the x87.
#
#   -std=gnu17
#       GCC 15 made C23 the default, where bool is a keyword and an empty
#       parameter list means "no parameters" -- both of which old C library
#       code trips over. newlib is C99/C11 code; it is compiled as such.
#
#   -ffunction-sections -fdata-sections
#       One section per function and per object, so the programs' link with
#       --gc-sections drops what is not called even inside one .o. printf
#       pulls in a lot; this is what keeps a hello world small anyway.
#
#   -DHAVE_RENAME
#       Without it newlib implements rename() as link() plus unlink(), and a
#       FAT volume has no hard links -- every rename would fail with EMLINK.
#       With it, rename() calls _rename() in libtomatos.a.
#
#   -Wa,--noexecstack
#       newlib's hand-written i386 assembly (memcpy, strlen, setjmp, ...)
#       does not say whether it needs an executable stack, and binutils 2.42
#       and later warn at every link that such an object "implies" one. It
#       does not need one, and this says so in every object, which is what
#       the C files already say by themselves. (TomatOS has no NX bit and
#       user.ld writes no PT_GNU_STACK, so it is the warning that matters.)
#
#   -DMALLOC_ALIGNMENT=16
#       newlib's malloc hands out 8-byte aligned blocks on a 32-bit target.
#       The programs here use SSE2, whose 16-byte loads and stores (movaps,
#       movdqa) fault on anything less, and a compiler may use them on any
#       16-byte aligned type -- an __m128, a long double, a max_align_t --
#       that lives in a malloc()ed structure. The legacy malloc
#       (user/lib/malloc.c) aligns to 16 for the same reason; this makes
#       newlib's do the same, at the cost of up to 8 bytes per block.
#
#   -Wno-error=...
#       GCC 14 promoted three warnings to errors that code written before it
#       may still trigger. newlib 4.6.0.20260123 does not need them -- it was
#       built without them on GCC 13.3 (Ubuntu 24.04) and GCC 16.2 (Arch) --
#       so today they change nothing. They stay for the next release and the
#       next compiler: these are not errors this project should be able to
#       fail on, because the code is not ours to fix.
GCC_INCLUDE=$($CC -m32 -print-file-name=include)
[ -d "$GCC_INCLUDE" ] || die "\"$CC -m32 -print-file-name=include\" gave \"$GCC_INCLUDE\", which is not a directory. Is the 32-bit multilib installed (gcc-multilib on Ubuntu, lib32-gcc-libs on Arch)?"

CFLAGS_FOR_TARGET="-O2 -std=gnu17 -msse2 -mfpmath=sse -fno-pic -fno-pie
-fno-stack-protector -U_FORTIFY_SOURCE -fcf-protection=none
-fno-stack-clash-protection -fno-asynchronous-unwind-tables
-ffunction-sections -fdata-sections -Wa,--noexecstack
-nostdinc -idirafter $GCC_INCLUDE
-U__linux__ -U__linux -Ulinux -U__gnu_linux__ -U__unix__ -U__unix -Uunix
-DHAVE_RENAME -DMALLOC_ALIGNMENT=16
-Wno-error=implicit-function-declaration -Wno-error=int-conversion
-Wno-error=incompatible-pointer-types"
CFLAGS_FOR_TARGET=$(printf '%s' "$CFLAGS_FOR_TARGET" | tr '\n' ' ')

# Bumped by hand when something this script does to the result changes
# without any of the inputs above changing -- a file added to or removed from
# the install, say. Everything else that matters is in the key already.
RECIPE=1

# ---------------------------------------------------------------------------
# The key, and the early way out.
# ---------------------------------------------------------------------------
key() {
	printf 'newlib     %s\n' "$NEWLIB_VERSION"
	printf 'sha256     %s\n' "$NEWLIB_SHA256"
	printf 'recipe     %s\n' "$RECIPE"
	printf 'compiler   %s %s %s\n' "$CC" "$($CC -dumpfullversion)" "$($CC -dumpmachine)"
	printf 'configure  %s\n' "$(printf '%s' "$CONFIGURE_ARGS" | tr '\n' ' ')"
	printf 'cflags     %s\n' "$CFLAGS_FOR_TARGET"
}

WANT=$(key)

if [ -f "$KEYFILE" ] && [ -f "$INSTALL/i686-elf/lib/libc.a" ] &&
   [ "$(cat "$KEYFILE")" = "$WANT" ]; then
	exit 0
fi

if [ -f "$KEYFILE" ]; then
	echo "  NEWLIB  the installed library was built differently, rebuilding:"
	printf '%s\n' "$WANT" | diff "$KEYFILE" - | sed -n 's/^[<>]/          &/p' || true
fi

# ---------------------------------------------------------------------------
# The release: given, kept from an earlier run, or downloaded -- and in every
# case checked before a single byte of it is unpacked.
# ---------------------------------------------------------------------------
sha256_of() {
	if command -v sha256sum >/dev/null 2>&1; then
		sha256sum "$1" | cut -d' ' -f1
	else
		shasum -a 256 "$1" | cut -d' ' -f1
	fi
}

verified() {
	[ -f "$1" ] && [ "$(sha256_of "$1")" = "$NEWLIB_SHA256" ]
}

if [ -n "$NEWLIB_TARBALL" ]; then
	verified "$NEWLIB_TARBALL" ||
		die "$NEWLIB_TARBALL is not newlib $NEWLIB_VERSION: its SHA-256 is $(sha256_of "$NEWLIB_TARBALL" 2>/dev/null || echo unreadable), mk/newlib.mk expects $NEWLIB_SHA256."
	TARBALL=$NEWLIB_TARBALL
else
	TARBALL="$DIST/$TARNAME"
	if ! verified "$TARBALL"; then
		command -v curl >/dev/null 2>&1 ||
			die "curl is needed to download $TARNAME (or set NEWLIB_TARBALL to a copy on disk)."
		# A fresh, empty directory per download: nothing that was lying
		# around can be mistaken for what was fetched, and nothing fetched
		# lands next to anything else until it has been checked.
		mkdir -p "$DIST"
		rm -f "$DIST/$TARNAME"
		got=""
		for url in $URLS; do
			dl=$(mktemp -d "$NEWLIB_DIR/download.XXXXXX")
			echo "  GET     $url"
			if curl -fsSL --retry 2 --connect-timeout 20 -A tomatos-build \
			        -o "$dl/$TARNAME" "$url" &&
			   verified "$dl/$TARNAME"; then
				mv "$dl/$TARNAME" "$TARBALL"
				got=yes
			elif [ -f "$dl/$TARNAME" ]; then
				echo "          refused: SHA-256 $(sha256_of "$dl/$TARNAME"), expected $NEWLIB_SHA256"
			fi
			rm -rf "$dl"
			[ -n "$got" ] && break
		done
		[ -n "$got" ] ||
			die "could not download a $TARNAME with SHA-256 $NEWLIB_SHA256 from any of: $(echo $URLS). Without network, set NEWLIB_TARBALL=/path/to/$TARNAME."
	fi
fi

# ---------------------------------------------------------------------------
# Build. Quiet unless it goes wrong, and then loud: newlib's build prints some
# thousands of lines, none of them this project's business until one of them
# is an error.
# ---------------------------------------------------------------------------
rm -rf "$SRC" "$OBJ" "$INSTALL"
mkdir -p "$SRC" "$OBJ"

echo "  NEWLIB  unpacking $TARNAME"
tar -xzf "$TARBALL" -C "$SRC"
[ -x "$SRC/newlib-$NEWLIB_VERSION/configure" ] ||
	die "$TARNAME did not unpack to newlib-$NEWLIB_VERSION/."

JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)

# This runs under the project's make, whose MAKEFLAGS would follow newlib's
# make in: its -j as a jobserver the "-j$JOBS" below then overrides with a
# warning, and any VAR=value from the command line ("make CFLAGS=...") as an
# override inside newlib's own Makefiles, where it means something else
# entirely. newlib's build is a separate build and gets a clean slate.
unset MAKEFLAGS MFLAGS MAKELEVEL MAKEOVERRIDES GNUMAKEFLAGS

fail() {
	echo "  NEWLIB  $1 failed. The last 60 lines of $LOG:" >&2
	tail -60 "$LOG" >&2
	exit 1
}

echo "  NEWLIB  configuring $NEWLIB_VERSION for i686-elf with $CC $($CC -dumpfullversion) -m32"
# shellcheck disable=SC2086  # CONFIGURE_ARGS is a list of words on purpose
( cd "$OBJ" &&
  "$SRC/newlib-$NEWLIB_VERSION/configure" \
	--prefix="$INSTALL" \
	$CONFIGURE_ARGS \
	MAKEINFO=true \
	CC_FOR_TARGET="$CC -m32" \
	AS_FOR_TARGET="as --32" \
	LD_FOR_TARGET="ld -m elf_i386" \
	AR_FOR_TARGET=ar \
	RANLIB_FOR_TARGET=ranlib \
	NM_FOR_TARGET=nm \
	OBJDUMP_FOR_TARGET=objdump \
	READELF_FOR_TARGET=readelf \
	STRIP_FOR_TARGET=strip \
	CFLAGS_FOR_TARGET="$CFLAGS_FOR_TARGET" ) > "$LOG" 2>&1 || fail "configure"

# Only the target library. The top level would otherwise go looking for
# binutils and GCC to build for the host, which are not in the tarball, and
# libgloss, whose board support packages are for other machines than this.
echo "  NEWLIB  compiling (log: $LOG)"
make -C "$OBJ" -j"$JOBS" all-target-newlib >> "$LOG" 2>&1 || fail "the build"
make -C "$OBJ" install-target-newlib >> "$LOG" 2>&1 || fail "the install"

[ -f "$INSTALL/i686-elf/lib/libc.a" ] && [ -f "$INSTALL/i686-elf/lib/libm.a" ] ||
	fail "the install (no libc.a/libm.a)"

# libg.a is libc.a again under a name the old "-g links the debug C library"
# convention wanted. Nothing here links it.
rm -f "$INSTALL/i686-elf/lib/libg.a"

printf '%s\n' "$WANT" > "$KEYFILE"
echo "  NEWLIB  installed in $INSTALL"
