# ============================================================================
#  The network programs: fetch, and the libraries under it
#
#  fetch is a boot module (USER_PROGS in the Makefile) and a newlib program.
#  Under it are three libraries that a browser will want as well:
#
#    user/lib/http   URLs, the request, the response parser, and the step
#                    function that drives one GET over a non-blocking socket
#    user/lib/tls    BearSSL's client engine driven over that socket without
#                    waiting, and the generated root certificates
#    BearSSL         the TLS library itself, vendored unmodified in
#                    third_party/bearssl -- TOMATOS.txt there says where it
#                    came from, why it was chosen, and what each setting
#                    below is for
#
#  All three are compiled against newlib's headers, like the program that
#  links them: a library's idea of size_t, errno and FILE has to be the
#  program's. So their objects are on USER_NEWLIB_LIB_OBJS, which gives them
#  newlib's flags and makes them depend on newlib's stamp.
# ============================================================================

USER_FLAVOR_fetch := newlib

# --- BearSSL ----------------------------------------------------------------
#
# An archive, so a program carries only the parts its TLS configuration
# refers to: the library is large, and tls.c's profile names a fraction of
# it.
BEARSSL_DIR    := third_party/bearssl
BEARSSL_SRCS   := $(sort $(wildcard $(BEARSSL_DIR)/src/*.c $(BEARSSL_DIR)/src/*/*.c))
BEARSSL_OBJS   := $(patsubst $(BEARSSL_DIR)/src/%.c,$(USER_OBJ_DIR)/bearssl/%.o,$(BEARSSL_SRCS))
BEARSSL_A      := $(USER_OBJ_DIR)/libbearssl.a

BEARSSL_CONFIG := -DBR_USE_URANDOM=0 -DBR_USE_WIN32_RAND=0 -DBR_RDRAND=0 \
                  -DBR_USE_UNIX_TIME=0 -DBR_USE_WIN32_TIME=0 \
                  -DBR_AES_X86NI=0 -DBR_SSE2=0 -DBR_POWER8=0 \
                  -DBR_64=0 -DBR_INT128=0 -DBR_UMUL128=0

# BearSSL's flags: the newlib programs' flags -- the same header search,
# the same list of host macros taken back, the same hardening switched off,
# one section per function -- with BearSSL's own C dialect, -O2 and its
# configuration in place of what is ours. Taken from NEWLIB_USER_CFLAGS
# rather than written out again, because the two must not drift apart: a
# library that disagrees with the program about the headers it was built
# against is the bug the flavour exists to prevent. Lazy (=), because that
# variable is defined after this file is read.
#
#   -std=gnu99 -O2         BearSSL's own expectation, and the handshake's
#                          public key arithmetic is the one hot path TomatOS
#                          has.
#   -fno-strict-aliasing   as BearSSL was built here before newlib: its
#                          engines are reached through pointers to their
#                          first member, and nothing is gained by letting
#                          the optimiser reason about that.
#   no -Wall               the code is not ours to change, so a warning in
#                          it is not ours to fix either.
#
# GCC's header directory is part of the newlib flags already; BearSSL's x86
# parts include <x86intrin.h> and <cpuid.h> from it even with the code
# behind them switched off.
BEARSSL_CFLAGS = $(filter-out -std=% -O% -Wall,$(NEWLIB_USER_CFLAGS)) \
	-std=gnu99 -O2 -fno-strict-aliasing \
	-I $(BEARSSL_DIR)/inc -I $(BEARSSL_DIR)/src \
	$(BEARSSL_CONFIG)

$(USER_OBJ_DIR)/bearssl/%.o: $(BEARSSL_DIR)/src/%.c
	@mkdir -p $(dir $@)
	@echo "  CC/TLS  $<"
	@$(CC) $(BEARSSL_CFLAGS) $(DEPFLAGS) -c $< -o $@

$(BEARSSL_A): $(BEARSSL_OBJS)
	@echo "  AR/U    $@"
	@rm -f $@
	@$(AR) rcs $@ $^

# --- http and tls -------------------------------------------------------------
#
# Two plain objects rather than archives: every program that links one uses
# all of it. tls.c and trust_anchors.c include BearSSL's header; nothing
# else needs its directory on the include path. It is added to
# NEWLIB_USER_CFLAGS for these two objects alone, because USER_CFLAGS is
# set for every newlib object further down the Makefile and that later
# assignment would replace anything appended to it here.
USER_HTTP_OBJ  := $(USER_OBJ_DIR)/lib/http/http.o
USER_TLS_OBJS  := $(USER_OBJ_DIR)/lib/tls/tls.o $(USER_OBJ_DIR)/lib/tls/trust_anchors.o

$(USER_TLS_OBJS): NEWLIB_USER_CFLAGS += -I $(BEARSSL_DIR)/inc

USER_LIBS_fetch := $(USER_HTTP_OBJ) $(USER_TLS_OBJS) $(BEARSSL_A)

USER_NEWLIB_LIB_OBJS += $(USER_HTTP_OBJ) $(USER_TLS_OBJS) $(BEARSSL_OBJS)
USER_MK_OBJS         += $(USER_HTTP_OBJ) $(USER_TLS_OBJS) $(BEARSSL_OBJS)
