# TomatOS - SSH (v0.10): Monocypher, the SSH library and its programs
#
# Included by the Makefile, like the other mk/*.mk fragments.
#
# --- Monocypher -----------------------------------------------------------------
#
# Ed25519 (RFC 8032, with SHA-512) and Argon2 for SSH; everything else SSH
# needs comes from BearSSL (mk/net.mk). third_party/monocypher/TOMATOS.txt
# says what was taken and why. An archive, like BearSSL, so a program
# carries only what it calls.
MONOCYPHER_DIR   := third_party/monocypher
MONOCYPHER_SRCS  := $(MONOCYPHER_DIR)/src/monocypher.c \
                    $(MONOCYPHER_DIR)/src/optional/monocypher-ed25519.c
MONOCYPHER_OBJS  := $(patsubst $(MONOCYPHER_DIR)/src/%.c,$(USER_OBJ_DIR)/monocypher/%.o,$(MONOCYPHER_SRCS))
MONOCYPHER_A     := $(USER_OBJ_DIR)/libmonocypher.a

# The programs' flags with Monocypher's own dialect and -O2, the way
# BEARSSL_CFLAGS is made and for the same reasons (mk/net.mk). Lazy, because
# USER_CFLAGS is defined after this file is read.
MONOCYPHER_CFLAGS = $(filter-out -std=% -O% -Wall,$(USER_CFLAGS)) \
	-std=gnu99 -O2 -I $(MONOCYPHER_DIR)/src

$(USER_OBJ_DIR)/monocypher/%.o: $(MONOCYPHER_DIR)/src/%.c
	@mkdir -p $(dir $@)
	@echo "  CC/MC   $<"
	@$(CC) $(MONOCYPHER_CFLAGS) $(DEPFLAGS) -c $< -o $@

# Compiled against newlib's headers like every library a program links, so
# it waits for them and is rebuilt with them (USER_ALL_OBJS, Makefile).
USER_MK_OBJS += $(MONOCYPHER_OBJS)

$(MONOCYPHER_A): $(MONOCYPHER_OBJS)
	@echo "  AR/U    $@"
	@rm -f $@
	@$(AR) rcs $@ $^

# --- programs ---------------------------------------------------------------
#
# sshtest checks the cryptography against published vectors before anything
# talks to a real server (user/sshtest).
USER_PROGS += sshtest
USER_LIBS_sshtest = $(MONOCYPHER_A)
$(USER_OBJ_DIR)/sshtest/%.o: USER_CFLAGS += -I $(MONOCYPHER_DIR)/src
