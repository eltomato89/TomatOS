# ============================================================================
#  TomatOS -- the build container
#
#  Build:   docker build --platform linux/amd64 -t tomatos-build3 tools/docker
#  Use:     docker run --rm --platform linux/amd64 -v "$PWD":/src -w /src \
#                tomatos-build3 make -j8 bootdisk
#
#  The same Ubuntu release and the same packages as the CI runner
#  (.github/workflows/build.yml), so that a build that works here works
#  there: both install tools/docker/packages.txt, and both get mtools from
#  tools/docker/mtools.sh. The container holds tools only -- the source is
#  mounted at /src, and everything the build makes lands in the mounted
#  build/, newlib included (tools/build-newlib.sh downloads and builds it
#  there on the first build, about a minute, and then not again).
#
#  linux/amd64 on purpose, also on an ARM Mac: the Makefile wants the
#  x86 gcc-multilib, which has no arm64 build. Docker runs it under
#  emulation; slower, but the same compiler the CI uses.
# ============================================================================
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

COPY packages.txt mtools.sh /tmp/tomatos/

# The comments in packages.txt are stripped with the same expression the
# workflow uses.
RUN apt-get update \
 && sed 's/#.*//' /tmp/tomatos/packages.txt | xargs apt-get install -y --no-install-recommends \
 && rm -rf /var/lib/apt/lists/*

# Ubuntu 24.04's mtools cannot reserve the boot chain's sectors; no count
# given, so the pinned release is built unconditionally.
RUN sh /tmp/tomatos/mtools.sh && rm -rf /tmp/tomatos

WORKDIR /src
