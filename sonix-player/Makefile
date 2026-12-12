# Makefile for sonix_player

# Target executables
HOST_BIN = sonix_player_host
TARGET_BIN = sonix_player
# Built from launcher/, see "sonix_launch" below.
LAUNCH_BIN = sonix_launch
# Built from logo/, see "sonix_logo" below.
LOGO_BIN = sonix_logo
# Built from webcgi/, see "sonix_webcgi" below.
WEBCGI_BIN = sonix_webcgi

# The unstripped copy of the target binary, kept beside the stripped one.
#
# It is what a backtrace, addr2line or gdb need: the stripped binary that goes
# on the device carries no symbol table and no DWARF, so an address out of a
# crash log means nothing without this file. The two are the same build, so an
# address from one resolves in the other.
TARGET_DEBUG_BIN = sonix_player_debug

LVGL_DIR = $(CURDIR)/lvgl

CC = gcc
CXX = g++

# The target build is Buildroot's: buildroot/package/sonix-player in
# sonix-tree runs it (`./build_rootfs.sh sonix-player-rebuild` there) with its
# own cross compiler and the root fs's libraries -- FreeType, opusfile and
# wavpack, found through PKG_CONFIG_TARGET. Run by hand, these have to point
# at a Buildroot output's host/bin.
CROSS_CC ?=
CROSS_CXX ?=
CROSS_STRIP ?=
PKG_CONFIG_TARGET ?= pkg-config

ifneq ($(filter target $(TARGET_BIN) $(LAUNCH_BIN) $(LOGO_BIN),$(MAKECMDGOALS)),)
ifeq ($(CROSS_CC),)
$(error the target is built by Buildroot: ./build_rootfs.sh sonix-player-rebuild in sonix-tree (or give CROSS_CC, CROSS_CXX, CROSS_STRIP and PKG_CONFIG_TARGET))
endif
endif

# The interface uses the per-flag object API (lv_obj_set_hidden() and the
# rest) and lv_text_ap_strlen(), neither of which exists before 9.6. It also
# includes some of LVGL's private headers (lv_timer_private.h,
# lv_event_private.h, lv_roller_private.h and others) from src/.
LVGL_VER = 9.6.0

# Which LVGL: inside sonix-tree, the one its Buildroot package builds the
# player with (SONIX_LVGL_VERSION, a commit or a tag), so the host build and the
# device's are the same LVGL and the version is set in one place. On its own,
# this repository takes the v$(LVGL_VER) tag.
LVGL_TREE_MK = $(CURDIR)/../../buildroot/package/sonix-lvgl/sonix-lvgl.mk
ifneq ($(wildcard $(LVGL_TREE_MK)),)
LVGL_REF := $(strip $(shell sed -n 's/^SONIX_LVGL_VERSION *= *//p' $(LVGL_TREE_MK)))
ifeq ($(LVGL_REF),)
$(error no SONIX_LVGL_VERSION in $(LVGL_TREE_MK))
endif
else
LVGL_REF := v$(LVGL_VER)
endif
LVGL_URL = https://github.com/lvgl/lvgl.git
# A commit is fetched alone (it has no name to clone by); a tag is fetched
# with its name, so the check below can find it.
LVGL_REFSPEC := $(if $(shell echo '$(LVGL_REF)' | grep -Ex '[0-9a-f]{40}'),$(LVGL_REF),refs/tags/$(LVGL_REF):refs/tags/$(LVGL_REF))

# Self-bootstrap: fetch LVGL if it doesn't exist yet before evaluating variables
ifeq ($(wildcard $(LVGL_DIR)),)
$(info Fetching LVGL $(LVGL_REF)...)
$(shell git init -q $(LVGL_DIR) && git -C $(LVGL_DIR) fetch -q --depth 1 $(LVGL_URL) $(LVGL_REFSPEC) && \
	git -C $(LVGL_DIR) checkout -q FETCH_HEAD >&2)
endif

# Read out of the headers, so a checkout with no git history still answers.
# All three places are tried: the macros sit in lvgl.h up to 9.1, in
# lv_version.h from 9.2 and in include/lvgl/lv_version.h from 9.6.
LVGL_VER_FOUND := $(shell sed -n 's/^\#define LVGL_VERSION_\(MAJOR\|MINOR\|PATCH\) *\([0-9]*\).*/\2/p' \
					$(LVGL_DIR)/include/lvgl/lv_version.h $(LVGL_DIR)/lv_version.h $(LVGL_DIR)/lvgl.h \
					2>/dev/null | head -3 | paste -sd. -)
ifneq ($(LVGL_VER_FOUND),)
ifneq ($(firstword $(shell printf '%s\n' $(LVGL_VER) $(LVGL_VER_FOUND) | sort -V)),$(LVGL_VER))
$(warning lvgl/ holds $(LVGL_VER_FOUND) and this player needs $(LVGL_VER) or later.)
$(warning Remove the lvgl directory and run make again to fetch the right one.)
$(error wrong LVGL version)
endif
endif

# A git checkout also has to be LVGL_REF itself. Buildroot's copy (the target
# build's lvgl/ link) has no .git and was checked by its hash instead.
ifneq ($(wildcard $(LVGL_DIR)/.git),)
LVGL_HAVE := $(shell git -C $(LVGL_DIR) rev-parse HEAD 2>/dev/null)
LVGL_WANT := $(shell git -C $(LVGL_DIR) rev-parse -q --verify '$(LVGL_REF)^{commit}' 2>/dev/null)
ifneq ($(LVGL_HAVE),$(LVGL_WANT))
$(warning lvgl/ is at '$(LVGL_HAVE)' and this player needs $(LVGL_REF).)
$(warning In lvgl/: git fetch --depth 1 $(LVGL_URL) $(LVGL_REFSPEC) && git checkout FETCH_HEAD)
$(warning (or remove the lvgl directory and run make again).)
$(error wrong LVGL commit)
endif
endif

# Compile flags.
#
#   -DLV_CONF_INCLUDE_SIMPLE=1  lets lv_conf.h be included as "lv_conf.h".
#   -MMD -MP                    write a .d per object, pulled back in at the
#                               bottom of this file so a header edit rebuilds.
#   -D_FILE_OFFSET_BITS=64      required on the 32-bit target: without it
#                               readdir()/stat() fail with EOVERFLOW on an inode
#                               or offset wider than 32 bits, which an exFAT
#                               card produces routinely.
CFLAGS = -O3 -g -Wall -MMD -MP -D_FILE_OFFSET_BITS=64 -I. -I$(LVGL_DIR) -DLV_CONF_INCLUDE_SIMPLE=1 -DGB_CORE=1

# Warnings on top of -Wall, for the player's own C (src/, not LVGL and not the
# Game Boy core's C++). Each one either found nothing in this code or found
# something that was fixed; none is there for show.
#
#   -Wextra                     less -Wmissing-field-initializers: a partly
#                               filled initializer is ordinary C
#   -Wstrict-prototypes         f() is "any arguments" in C; f(void) is none
#   -Wold-style-definition
#   -Wmissing-prototypes        an exported function with no declaration in a
#                               header, or a local one missing its `static`
#   -Wredundant-decls
#   -Wwrite-strings             string literals are const
#   -Wshadow
#   -Wdouble-promotion          float maths silently done in double
#   -Wnull-dereference -Wundef -Wpointer-arith -Wvla
#   -Wduplicated-cond -Wnested-externs -Wformat-security
#
# Left out, measured: -Wconversion and -Wsign-conversion (over 1300, nearly
# all deliberate sample and size conversions), -Wswitch-enum (the default:
# cases mean it), -Wformat-nonliteral (translated strings are format strings
# on purpose), -Wcast-qual, -Wbad-function-cast, -Wfloat-equal,
# -Wlogical-op / -Wduplicated-branches, whose every hit was a false positive,
# and -Wjump-misses-init: a C++ rule, and in this code every goto it names lands
# on an exit that reads none of what it skipped (-Wmaybe-uninitialized, in
# -Wall, is what catches one that does). And -Wcast-align: silent on x86 and,
# on MIPS, about 60 casts of byte buffers to wider types (sample buffers,
# LVGL draw buffers, socket addresses), aligned in fact; it cannot tell those
# from one that is not.
#
# `make warn` builds the host binary with these as errors.
APP_WARN = -Wextra -Wno-missing-field-initializers -Wstrict-prototypes -Wold-style-definition \
		   -Wmissing-prototypes -Wredundant-decls -Wwrite-strings -Wshadow \
		   -Wdouble-promotion -Wnull-dereference -Wundef -Wpointer-arith -Wvla \
		   -Wduplicated-cond -Wnested-externs -Wformat-security
# Vendored decoders stay as upstream wrote them.
VENDORED_WARN_OFF = -Wno-shadow -Wno-missing-prototypes -Wno-double-promotion
VENDORED_OBJS = build_host/system/decode/stb_vorbis.o build_target/system/decode/stb_vorbis.o \
				build_host/system/image/stb_image_impl.o build_target/system/image/stb_image_impl.o \
				build_host/system/decode/alac/%.o build_target/system/decode/alac/%.o
$(VENDORED_OBJS): APP_WARN += $(VENDORED_WARN_OFF)
# The libraries the player links, found through pkg-config: on the host the
# system's (libfreetype-dev, libopusfile-dev, libwavpack-dev, libssl-dev,
# libfdk-aac-dev, libsndfile1-dev, zlib1g-dev, libsqlite3-dev), on the target the root fs's
# (Buildroot's).
PLAYER_PKGS = freetype2 opusfile wavpack openssl fdk-aac sndfile zlib sqlite3

# opusfile.h includes <opus_multistream.h> unprefixed, so the opus/ directory
# has to be among the -I in both cases.
HOST_CFLAGS = $(CFLAGS) -DHOST_BUILD=1 $(shell sdl2-config --cflags) $(shell pkg-config --cflags $(PLAYER_PKGS))
# -march=mips32r2: the X1600's core runs MIPS32r2, which gives mul, madd,
# conditional moves and no load delay slots. Buildroot's compiler defaults to
# it already; it is spelled out so the flags say what the code is tuned for.
#
# -mno-madd4: no madd.s/msub.s. Every float multiply and add stays a separate,
# separately rounded instruction, as in a MIPS I build.
#
# -mplt: the player is an executable at a fixed address, so its code need not
# be position-independent. Without this GCC compiles it as if it were a shared
# library: every function that calls another sets up $gp, every call loads its
# target from the GOT and jumps through a register, $gp is reloaded after each
# call, and every global is two loads. With it a call is a plain jal and a
# global is lui+lw; calls into the shared libraries go through a PLT the linker
# builds, and their data (stdout, stderr) is copied into the executable. The
# arithmetic is untouched: only how code and data are reached. Needs a dynamic
# linker with MIPS PLT support, which glibc has had since 2.9. Ignored for
# anything built with -fPIC, and so the player is built with -fno-pie/-no-pie:
# Buildroot's compiler makes every program position-independent unless told
# otherwise.
#
# -ffunction-sections -fdata-sections: every function and every object in a
# section of its own, so that --gc-sections (TARGET_LDFLAGS) can leave out the
# ones nothing calls -- the LVGL widgets the interface never creates, for one.
# The player locks its code into RAM at startup
# (lock_code_pages in src/system/core/guard.c), so code that is never run is memory that is
# never given back. What stays is compiled exactly as before.
# speexdsp's resampler is for Bluetooth only (src/system/audio/resample.c),
# which the host build does not have: the device build alone links it.
TARGET_PKGS = $(PLAYER_PKGS) speexdsp
TARGET_LIB_CFLAGS = $(shell $(PKG_CONFIG_TARGET) --cflags $(TARGET_PKGS))
TARGET_LIB_LIBS = $(shell $(PKG_CONFIG_TARGET) --libs $(TARGET_PKGS))
NOPIE_CFLAGS = -fno-pie
NOPIE_LDFLAGS = -no-pie
TARGET_CFLAGS = $(CFLAGS) -march=mips32r2 -mno-madd4 -mplt -ffunction-sections -fdata-sections \
				-I$(LVGL_DIR)/src $(TARGET_LIB_CFLAGS) $(NOPIE_CFLAGS)

# How hard each target object is optimised, on top of TARGET_CFLAGS (the last
# -O on the command line is the one that counts).
#
# -O3 inlines and unrolls, and the code grows with it: worth it where the
# player spends its time with music playing or a game running, and nowhere
# else. Locked into RAM as all the code is (see above), the rest at -O2 is
# about half a megabyte given back, and on a core with a small instruction
# cache, smaller code is seldom slower code.
#
# The hot paths: the audio chain and its effects, the decoders, the Game Boy
# core, and LVGL's software renderer and colour mixing.
#
# TARGET_OPT is per object: the default level everywhere, the hot one on the
# objects matching TARGET_HOT_PATTERNS.
TARGET_DEFAULT_OPT = -O2
TARGET_HOT_OPT = -O3
TARGET_HOT_PATTERNS = build_target/system/audio/% build_target/system/decode/% build_target/gb/% \
					  build_target/lvgl/src/draw/sw/% build_target/lvgl/src/misc/lv_color%
TARGET_OPT = $(TARGET_DEFAULT_OPT)
$(TARGET_HOT_PATTERNS): TARGET_OPT = $(TARGET_HOT_OPT)

# The C++ in this project is the Game Boy core (src/gb, Gearboy) plus the facade
# that makes it callable from the player, which is C.
#
#   -DGEARBOY_DISABLE_DISASSEMBLER  drops the disassembler and the breakpoints:
#       they are for Gearboy's own debugger, which is not here.
#   -fno-exceptions -fno-rtti       the core uses neither, and without them a
#       few tables and some dead code go away.
#   The -I are needed because Gearboy's sources include each other by short name
#       ("Video.h"), as if they were in their own directory -- which is how they
#       sit upstream, and they are not touched so that the next update does not
#       have to be merged by hand.
#   -Wno-attributes                 Gearboy declares InvalidOPCode() noinline
#       first and inline afterwards. Upstream code, left alone on purpose (see
#       src/gb/README.md).
GB_CFLAGS = -DGEARBOY_DISABLE_DISASSEMBLER -fno-exceptions -fno-rtti -Wno-attributes \
			-Isrc/gb/core -Isrc/gb/miniz
HOST_CXXFLAGS = $(HOST_CFLAGS) $(GB_CFLAGS)
TARGET_CXXFLAGS = $(TARGET_CFLAGS) $(GB_CFLAGS)

# Link flags
#
# -static-libstdc++ -static-libgcc: the Game Boy core is the only C++ on the
# device, and the firmware packer leaves libstdc++.so out of the image, so the
# player carries the little of it the core uses.
#
# Target only. On the host they ask for a static libstdc++ that most
# distributions do not ship, and the link fails with "cannot find -lstdc++".
GB_LDFLAGS = -static-libstdc++ -static-libgcc
HOST_LDFLAGS = $(shell sdl2-config --libs) -lpthread -lm -ldl -lasound $(shell pkg-config --libs $(PLAYER_PKGS))
#
# --gc-sections: the other half of -ffunction-sections (see TARGET_CFLAGS).
TARGET_LDFLAGS = $(TARGET_LIB_LIBS) -lpthread -lm -ldl -lasound \
				 $(GB_LDFLAGS) -Wl,--gc-sections $(NOPIE_LDFLAGS)

# Source files. src/gb holds a .c as well (the miniz shell) alongside the C++
# core, so both searches reach into it.
APP_SRCS := $(shell find src -name '*.c')
LVGL_SRCS = $(shell find $(LVGL_DIR)/src -type f -name '*.c')

# The C++ here is the Game Boy core under src/gb/core plus its facade. Separate
# list because it takes different flags, and the link goes through the C++
# compiler so that libstdc++ comes along.
APP_CXX_SRCS := $(shell find src/gb -name '*.cpp')
HOST_LD = $(CXX)
TARGET_LD = $(CROSS_CXX)

# Object files
HOST_OBJS = $(APP_SRCS:src/%.c=build_host/%.o) $(APP_CXX_SRCS:src/%.cpp=build_host/%.opp) \
			$(LVGL_SRCS:$(LVGL_DIR)/%.c=build_host/lvgl/%.o)
TARGET_OBJS = $(APP_SRCS:src/%.c=build_target/%.o) $(APP_CXX_SRCS:src/%.cpp=build_target/%.opp) \
			  $(LVGL_SRCS:$(LVGL_DIR)/%.c=build_target/lvgl/%.o)

.PHONY: all host target clean compile_commands.json warn

all: host compile_commands.json

host: $(HOST_BIN) compile_commands.json

# The player's C, compiled for the host with its warnings as errors (see
# APP_WARN). Everything is recompiled: an object already built would otherwise
# keep its warnings to itself. Not part of the firmware build, where a newer
# compiler's new warnings must not stop a release.
warn:
	rm -rf build_host
	$(MAKE) host WARN_ERROR=-Werror

$(HOST_BIN): $(HOST_OBJS)
	$(HOST_LD) -o $@ $(HOST_OBJS) $(HOST_LDFLAGS)
	@echo "Host build complete: Run './$(HOST_BIN)' to start the simulator."

# The key that opens streaming-keys.bin (src/system/streaming/streamkeys.h),
# kept outside git and compiled into streamkeys.c. The header is rewritten only
# when the key changes. Without the key file the build still works and the
# player reads only a plain streaming-keys.ini.
STREAMKEYS_KEY ?= streaming-keys.key
STREAMKEYS_KEY_H = build_gen/streamkeys_key.h
$(STREAMKEYS_KEY_H): FORCE
	@mkdir -p $(dir $@)
	@{ echo '// Generated by the Makefile from $(STREAMKEYS_KEY). Not in git.'; \
	  if [ -f "$(STREAMKEYS_KEY)" ]; then \
		hex=$$(tr -dc '0-9a-fA-F' < "$(STREAMKEYS_KEY)"); \
		[ $${#hex} -eq 64 ] || { echo "$(STREAMKEYS_KEY) is not 32 bytes of hex" >&2; exit 1; }; \
		echo '#define STREAMKEYS_KEY_LEN 32'; \
		echo "static const unsigned char streamkeys_key[STREAMKEYS_KEY_LEN] = {$$(echo $$hex | sed 's/../0x&,/g')};"; \
	  else \
		echo '#define STREAMKEYS_KEY_LEN 0'; \
	  fi; } > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; \
		if [ -f "$(STREAMKEYS_KEY)" ]; then echo "streamkeys: key from $(STREAMKEYS_KEY)"; \
		else echo "streamkeys: no $(STREAMKEYS_KEY), this build reads only a plain streaming-keys.ini"; fi; fi
build_host/system/streaming/streamkeys.o build_target/system/streaming/streamkeys.o: $(STREAMKEYS_KEY_H)

build_host/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(HOST_CFLAGS) $(APP_WARN) $(WARN_ERROR) -c $< -o $@

build_host/%.opp: src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(HOST_CXXFLAGS) -c $< -o $@

build_host/lvgl/%.o: $(LVGL_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(HOST_CFLAGS) -c $< -o $@

target: $(TARGET_BIN) $(LAUNCH_BIN) $(LOGO_BIN) $(WEBCGI_BIN) compile_commands.json

$(TARGET_BIN): $(TARGET_OBJS)
	$(TARGET_LD) -o $@ $(TARGET_OBJS) $(TARGET_LDFLAGS)
	@$(MAKE) --no-print-directory strip-target
	@echo "Target build complete: File ready at '$(TARGET_BIN)'"

# ---------------------------------------------------------------------------
# sonix_launch
#
# The process sonix_player.sh hands itself over to: it starts the player and
# reboots the device when the player exits (launcher/sonix_launch.c). No libc
# and no loader, so it is built on its own: static, freestanding, non-PIC, and
# with the loop idioms GCC would turn into memset or strlen calls left as loops.
# The packer takes it from next to itself, like sonix_player.
# ---------------------------------------------------------------------------

LAUNCH_CFLAGS = -Os -Wall -Wextra -march=mips32r2 -mno-abicalls -fno-pic -G0 -static -nostdlib \
				-ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -fno-stack-protector \
				-fno-asynchronous-unwind-tables -Wl,-e,__start $(NOPIE_CFLAGS) $(NOPIE_LDFLAGS)

$(LAUNCH_BIN): launcher/sonix_launch.c
	$(CROSS_CC) $(LAUNCH_CFLAGS) -o $@ $<
	$(CROSS_STRIP) $@
	@echo "sonix_launch: $$(wc -c < $@) bytes"

# ---------------------------------------------------------------------------
# sonix_logo
#
# Draws the boot logo for S11jpeg_display_shell, and for the player when it
# shows the logo itself (logo/sonix_logo.c). A small program of its own with
# stb_image built in. The packer takes it from next to itself.
# ---------------------------------------------------------------------------

LOGO_CFLAGS = -Os -Wall -Wextra -march=mips32r2 -mno-madd4 -mplt -ffunction-sections -fdata-sections \
			  -I. $(NOPIE_CFLAGS)
LOGO_LDFLAGS = -Wl,--gc-sections -lpthread $(NOPIE_LDFLAGS)

$(LOGO_BIN): logo/sonix_logo.c src/system/image/stb_image.h
	$(CROSS_CC) $(LOGO_CFLAGS) -o $@ $< $(LOGO_LDFLAGS)
	$(CROSS_STRIP) $@
	@echo "sonix_logo: $$(wc -c < $@) bytes"

# ---------------------------------------------------------------------------
# sonix_webcgi
#
# The Wi-Fi transfer page's CGI programs, one program under all their names
# (webcgi/sonix_webcgi.c, src/system/net/webcgi.h). libc only: thttpd starts
# it once per request.
# ---------------------------------------------------------------------------

WEBCGI_CFLAGS = -Os -Wall -Wextra -march=mips32r2 -mno-madd4 -mplt -ffunction-sections -fdata-sections \
				-I. $(NOPIE_CFLAGS)
WEBCGI_LDFLAGS = -Wl,--gc-sections $(NOPIE_LDFLAGS)

$(WEBCGI_BIN): webcgi/sonix_webcgi.c src/system/net/webcgi.h
	$(CROSS_CC) $(WEBCGI_CFLAGS) -o $@ $< $(WEBCGI_LDFLAGS)
	$(CROSS_STRIP) $@
	@echo "sonix_webcgi: $$(wc -c < $@) bytes"

# ---------------------------------------------------------------------------
# Splitting the link output in two
#
# The cross strip and not the host one. /usr/bin/strip is built for x86-64 and
# answers "file format not recognized" on a MIPS binary -- and it says so on
# stderr while exiting non-zero, which would take the whole build down.
# ---------------------------------------------------------------------------

.PHONY: strip-target
strip-target:
	@if [ ! -f "$(TARGET_BIN)" ]; then \
		exit 0; \
	fi; \
	cp -f $(TARGET_BIN) $(TARGET_DEBUG_BIN); \
	$(CROSS_STRIP) $(TARGET_BIN); \
	echo "strip-target: symbols in '$(TARGET_DEBUG_BIN)' ($$(du -h $(TARGET_DEBUG_BIN) | cut -f1)), stripped '$(TARGET_BIN)' ($$(du -h $(TARGET_BIN) | cut -f1))"


# The flags every target object was compiled with, the optimisation levels
# included. Rewritten only when they differ, so a change of flags rebuilds
# everything and nothing else does.
TARGET_FLAGS_STAMP = build_target/.flags
TARGET_FLAGS_LINE = $(TARGET_CFLAGS) $(APP_WARN) | $(TARGET_CXXFLAGS) | $(TARGET_DEFAULT_OPT) $(TARGET_HOT_OPT) $(TARGET_HOT_PATTERNS)
$(TARGET_FLAGS_STAMP): FORCE
	@mkdir -p $(dir $@)
	@echo '$(TARGET_FLAGS_LINE)' | cmp -s - $@ || \
		echo '$(TARGET_FLAGS_LINE)' > $@
FORCE:

build_target/%.o: src/%.c $(TARGET_FLAGS_STAMP)
	@mkdir -p $(dir $@)
	$(CROSS_CC) $(TARGET_CFLAGS) $(APP_WARN) $(TARGET_OPT) -c $< -o $@

build_target/%.opp: src/%.cpp $(TARGET_FLAGS_STAMP)
	@mkdir -p $(dir $@)
	$(CROSS_CXX) $(TARGET_CXXFLAGS) $(TARGET_OPT) -c $< -o $@

build_target/lvgl/%.o: $(LVGL_DIR)/%.c $(TARGET_FLAGS_STAMP)
	@mkdir -p $(dir $@)
	$(CROSS_CC) $(TARGET_CFLAGS) $(TARGET_OPT) -c $< -o $@

# For the Zed/clangd LSP: autofill and hover popups.
compile_commands.json:
	@python3 generate_compile_commands.py

clean:
	rm -rf build_host build_target build_gen $(HOST_BIN) $(TARGET_BIN) $(TARGET_DEBUG_BIN) $(LAUNCH_BIN) $(LOGO_BIN) $(WEBCGI_BIN) compile_commands.json compile_flags.txt

# Header dependencies recorded by -MMD (see CFLAGS). The dashes keep make quiet
# on the first build, when no .d files exist yet. The C++ objects end in .opp
# so the two compile rules cannot overlap, which is why both suffixes are
# substituted -- otherwise make reads an object file as a makefile.
-include $(patsubst %.opp,%.d,$(patsubst %.o,%.d,$(HOST_OBJS)))
-include $(patsubst %.opp,%.d,$(patsubst %.o,%.d,$(TARGET_OBJS)))
