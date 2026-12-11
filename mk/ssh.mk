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

# --- the SSH library ------------------------------------------------------------
#
# user/lib/ssh: the transport, user authentication and channels for both
# ends of a connection, and the keys (tomatos/ssh.h; docs/ssh.md). An
# archive like the two libraries under it, so a program that only handles
# keys -- sshkeygen -- does not carry the key exchange. Compiled by the
# Makefile's user rule with the programs' flags and -Wall, since the code
# is ours; BearSSL's and Monocypher's headers are added for these objects
# alone.
LIBSSH_SRCS := $(sort $(wildcard $(USER_LIB_DIR)/ssh/*.c))
LIBSSH_OBJS := $(patsubst $(USER_DIR)/%.c,$(USER_OBJ_DIR)/%.o,$(LIBSSH_SRCS))
LIBSSH_A    := $(USER_OBJ_DIR)/libssh.a
SSH_INCS     = -I $(BEARSSL_DIR)/inc -I $(MONOCYPHER_DIR)/src

$(LIBSSH_OBJS): USER_CFLAGS += $(SSH_INCS)

USER_MK_OBJS += $(LIBSSH_OBJS)

$(LIBSSH_A): $(LIBSSH_OBJS)
	@echo "  AR/U    $@"
	@rm -f $@
	@$(AR) rcs $@ $^

# What a program on the library links, in the order the linker needs: the
# library first, then what it calls.
SSH_LIBS = $(LIBSSH_A) $(MONOCYPHER_A) $(BEARSSL_A)

# --- programs ---------------------------------------------------------------
#
# ssh, the client. sshkeygen makes keys and prints fingerprints; nine
# letters, so its /BIN file has a VFAT long name (SSHKEYGEN.ELF) and the
# 8.3 alias SSHKEY~1.ELF, and the shell runs it by either.
USER_PROGS += ssh sshkeygen
USER_LIBS_ssh       = $(SSH_LIBS)
USER_LIBS_sshkeygen = $(SSH_LIBS)

# sshtest checks the cryptography against published vectors before anything
# talks to a real server (user/sshtest). It also tests the library's own
# pieces -- the packet ciphers, base64 -- and so includes its internal
# header.
USER_PROGS += sshtest
USER_LIBS_sshtest = $(SSH_LIBS)
$(USER_OBJ_DIR)/sshtest/%.o: USER_CFLAGS += $(SSH_INCS) -I $(USER_LIB_DIR)/ssh

# sshd, the server: the listener, one "sshd -i" process per connection, and
# the SFTP server inside the session (user/sshd; docs/ssh.md). The kernel
# starts it at boot when /ETC/SYSTEM.CFG says "sshd = on". sftp, the client,
# shares ssh's connecting and logging in through the library's cli.c
# (tomatos/sshcli.h).
USER_PROGS += sshd sftp
USER_LIBS_sshd = $(SSH_LIBS)
USER_LIBS_sftp = $(SSH_LIBS)
