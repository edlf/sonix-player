#!/bin/bash
#
# Builds HiByOS firmware images that boot Sonix Player -- one per model, from
# one binary and one set of assets -- on a root fs built from source
# (Buildroot, sonix-tree's build_rootfs.sh). The stock firmware is only read:
# the files of it that are HiBy's and have no source (STOCK_FILES, below) are
# copied onto that root fs, and the rest of it is left behind.
#
# sonix-tree's pack_firmware.sh runs it, with everything in place. What it
# needs sits next to it:
#
#   sonix_firmware_packer.sh   this script
#   r3proii_original.upt       the stock firmware of the R3 Pro II
#   r1_original.upt            the stock firmware of the R1
#   sonix_player               the binary to install, the same one for both
#   sonix_launch               waits for the player and reboots when it exits
#                              (optional: without it the launcher's shell does)
#   sonix_logo                 draws the boot logo (required: the boot logo
#                              script and the player call it)
#   kernel/xImage-R3PII        the kernel, one per model
#   kernel/xImage-R1
#   assets/
#       R3PII/                 the overlay, module_driver/ (the kernel's
#       R1/                    modules and their scripts) among it
#       |
#       v
#   r3proii.upt                one result per stock firmware present
#   r1.upt
#
# A model whose stock firmware is not here is skipped with a warning, so
# somebody who owns one of the two players can still run this and get theirs.
#
# One complete tree per model, and no shared layer: too much of what goes into
# an image belongs to the machine it is going into -- the touch driver is built
# against that kernel, the boot logos are drawn for that panel, and the audio
# pieces answer to that hardware. The files that really are the same in both,
# the language files and some of the images, are cheaper to copy than a rule
# about which layer wins.
#
# What that costs is the two trees drifting apart, so before each image this
# script lists the files the OTHER model has and this one does not. Usually
# that is deliberate; the once it is not, it says so.
#
# No questions asked: run it and it does the lot.
#
#   ./sonix_firmware_packer.sh --base-rootfs FILE    the images, on the root fs
#                                                    FILE (a tar, from
#                                                    build_rootfs.sh in
#                                                    sonix-tree)

set -euo pipefail

# --- options ---
BASE_ROOTFS=""
while [ $# -gt 0 ]; do
	case "$1" in
	--base-rootfs)
		[ $# -ge 2 ] || { echo "--base-rootfs needs a file" >&2; exit 1; }
		BASE_ROOTFS="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"
		[ -f "$BASE_ROOTFS" ] || { echo "no such file: $2" >&2; exit 1; }
		shift ;;
	-h|--help) sed -n '2,/^set -euo pipefail/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
	*) echo "unknown option: $1 (see --help)" >&2; exit 1 ;;
	esac
	shift
done
[ -n "$BASE_ROOTFS" ] || { echo "--base-rootfs FILE is needed (see --help)" >&2; exit 1; }
export COLUMNS=1

# --- terminal colours ---
RED='\033[1;31m'
GREEN='\033[1;32m'
BLUE='\033[0;34m'
YELLOW='\033[1;33m'
NC='\033[0m'

# Homebrew, for macOS.
export PATH="/opt/homebrew/bin:/opt/homebrew/sbin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin:$PATH"

say()  { echo -e "$@"; }
step() { echo -e "${BLUE}==>${NC} $*"; }
warn() { echo -e "${YELLOW}!!${NC}  $*"; }
die()  { echo -e "${RED}Error:${NC} $*" >&2; exit 1; }

# ==========================================================================
# Where everything lives
# ==========================================================================
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"

PLAYER_BIN="$SCRIPT_DIR/sonix_player"
LAUNCH_BIN="$SCRIPT_DIR/sonix_launch"
LOGO_BIN="$SCRIPT_DIR/sonix_logo"

# Kernels to install, one per model folder name: kernel/xImage-R3PII and so on.
# Not under assets/, which is copied into the rootfs.
KERNEL_DIR="$SCRIPT_DIR/kernel"

# The size of the partitions the two images are written to
KERNEL_MAX=$((0x500000))
ROOTFS_MAX=$((0x2d00000))

# The models, one line each: the assets folder, the stock firmware to start
# from, the image to write, and the device-name the player will read out of
# system-info.json. The last one is not decoration -- it is checked against the
# file the overlay actually landed, which is what stops an R1 image being built
# with the R3 Pro II's name in it and offering that model's updates.
MODELS=(
	"R3PII|r3proii_original.upt|r3proii.upt|HiBy R3 Pro II"
	"R1|r1_original.upt|r1.upt|HiBy R1"
)

WORK_DIR="$SCRIPT_DIR/temp"
OTA_DIR="$WORK_DIR/ota_v0"
SQUASH_DIR="$SCRIPT_DIR/squashfs-root"
MERGED_SQUASHFS="$SCRIPT_DIR/rootfs_original.squashfs"

# Paths inside the rootfs.
NEW_LAUNCHER="usr/bin/sonix_player.sh"
INIT_SCRIPT="etc/init.d/S92_03_start_music_player"
SYSTEM_INFO="usr/resource/sonix/components/system-info.json"

# The names thttpd runs the player under, for the transfer page. Kept in step
# with webcgi_names[] in src/system/net/webcgi.c.
WEB_CGI_NAMES=(list sonix-list upload download create move delete)

# All the stock firmware brings to the image: the files that are HiBy's and
# have no source. Paths in the stock root fs, copied to the same path in the
# new one; shell patterns are allowed, a folder is copied whole, and a pattern
# that matches nothing is skipped (the R3 Pro II has no AIC8800, and its
# bt_bcm/ has two more patch files than the R1's).
#
#   aic8800d40_sdio_fw/          the R1's AIC8800 Wi-Fi and Bluetooth firmware
#                                and its configuration (not lbh_server, AIC's
#                                closed tool in the same folder)
#   bt_bcm/                      the Broadcom Bluetooth patch files
#   wifi_bcm/nvram_*.txt         the BCM43430 modules' nvram; its firmware is
#                                linux-firmware's (lib/firmware/cypress, in
#                                the base), which does WPA3 where HiBy's two
#                                blobs in wifi_bcm/ do not
#   usr/share/web/...            the Wi-Fi transfer page; not its six closed
#                                CGI programs (cgi-bin/): Sonix Player answers
#                                those URLs itself (src/system/net/webcgi.h)
#                                and step 6 links their names to it
#
# The stock module_driver/ is not copied: the kernel's modules and scripts
# come with the assets. Only the R3 Pro II's sa_sound_hbc3000.ko is read, for
# the HBC3000 configuration in it (step 1c).
STOCK_FILES=(
	'lib/firmware/aic8800d40_sdio_fw/*.bin'
	'lib/firmware/aic8800d40_sdio_fw/*.txt'
	'lib/firmware/bt_bcm/*.hcd'
	'lib/firmware/wifi_bcm/nvram_*.txt'
	usr/share/web/index.html usr/share/web/favicon.ico usr/share/web/hostname
	usr/share/web/css usr/share/web/fonts usr/share/web/js usr/share/web/pages
)
STOCK_HBC="module_driver/sa_sound_hbc3000.ko"

# The working folders always go, whether the run succeeded or not.
cleanup() { rm -rf "$WORK_DIR" "$SQUASH_DIR" "$MERGED_SQUASHFS" 2>/dev/null || true; }
trap cleanup EXIT

say "${BLUE}###############################################${NC}"
say "${BLUE}###   SONIX PLAYER -- FIRMWARE PACKER       ###${NC}"
say "${BLUE}###############################################${NC}"
say ""

# ==========================================================================
# Portability: md5, file size, build stamp
# ==========================================================================
if command -v md5sum >/dev/null 2>&1; then
	get_md5() { md5sum "$1" | awk '{print $1}'; }
else
	get_md5() { md5 -q "$1"; }
fi

if stat -c%s . >/dev/null 2>&1; then
	get_size()  { stat -c%s "$1"; }
	# When the file was last written, as DDMMYYYYHHMM. GNU date takes the file
	# itself here; the BSD one takes seconds, which is why this is not one line
	# for both.
	get_stamp() { date -r "$1" +%d%m%Y%H%M; }
else
	get_size()  { stat -f%z "$1"; }
	get_stamp() { stat -f%Sm -t %d%m%Y%H%M "$1"; }
fi

# sed -i is spelled differently on the two systems, so nothing here uses it:
# the file is rewritten through a temporary and moved into place.
sed_file() {
	local expression="$1" file="$2"
	sed -E "$expression" "$file" > "$file.packer.tmp"
	mv "$file.packer.tmp" "$file"
}

# Copies FS_data, the HBC3000's FPGA configuration, out of the stock
# sa_sound_hbc3000.ko into a file: the array named by the module's symbol table,
# in its own section. perl because macOS and Linux both have it.
hbc3000_firmware() {
	perl -e '
		local $/;
		open(my $f, "<:raw", $ARGV[0]) or die "$ARGV[0]: $!\n";
		my $e = <$f>;
		substr($e, 0, 6) eq "\x7fELF\x01\x01" or die "$ARGV[0]: not a 32-bit little-endian ELF\n";
		my $shoff = unpack("V", substr($e, 0x20, 4));
		my ($shentsize, $shnum) = unpack("vv", substr($e, 0x2e, 4));
		my @sh = map { [unpack("V10", substr($e, $shoff + $_ * $shentsize, 40))] } 0 .. $shnum - 1;
		for my $s (grep { $_->[1] == 2 } @sh) {
			my $strtab = $sh[$s->[6]]->[4];
			for (my $o = 0; $o < $s->[5]; $o += 16) {
				my ($name, $value, $size, $info, $other, $shndx) =
					unpack("VVVCCv", substr($e, $s->[4] + $o, 16));
				next unless unpack("Z*", substr($e, $strtab + $name)) eq "FS_data";
				open(my $out, ">:raw", $ARGV[1]) or die "$ARGV[1]: $!\n";
				print $out substr($e, $sh[$shndx]->[4] + $value, $size);
				exit 0;
			}
		}
		die "$ARGV[0]: no FS_data\n";
	' "$1" "$2"
}

# Writes an image into the OTA folder the way the updater reads it: 512 KiB
# chunks named NAME.NNNN.<md5 of the previous chunk>, the first one named after
# the md5 of the whole image, and ota_md5_NAME.<md5 of the whole image> listing
# the md5 of every chunk in order. The image itself is consumed.
write_chunks() {
	local name="$1" image="$2"
	local whole_sum current_sum md5_file count suffix chunk f

	whole_sum="$(get_md5 "$image")"
	split -b 524288 -a 4 "$image" "$OTA_DIR/temp_chunk_"
	rm -f "$image"

	md5_file="$OTA_DIR/ota_md5_$name.$whole_sum"
	: > "$md5_file"

	count=0
	current_sum="$whole_sum"
	for f in "$OTA_DIR/temp_chunk_"*; do
		[ -e "$f" ] || continue
		suffix="$(printf "%04d" $count)"
		chunk="$OTA_DIR/$name.$suffix.$current_sum"
		mv "$f" "$chunk"
		current_sum="$(get_md5 "$chunk")"
		echo "$current_sum" >> "$md5_file"
		count=$((count + 1))
	done
	say "    $name: $count chunks"
}

# ==========================================================================
# What has to be there before anything is touched
# ==========================================================================
step "Checking what is needed"

# A string and not an array: bash 3.2, which is the one macOS ships, treats
# ${#array[@]} on an empty array as an unbound variable under `set -u`.
MISSING=""
for tool in 7z unsquashfs mksquashfs split tar; do
	command -v "$tool" >/dev/null 2>&1 || MISSING="$MISSING $tool"
done
# The ISO writer answers to more than one name depending on the system.
ISO_TOOL=""
for tool in mkisofs genisoimage xorrisofs; do
	if command -v "$tool" >/dev/null 2>&1; then
		ISO_TOOL="$tool"
		break
	fi
done
[ -n "$ISO_TOOL" ] || MISSING="$MISSING mkisofs"

if [ -n "$MISSING" ]; then
	die "missing:$MISSING
  Debian/Ubuntu:  sudo apt install p7zip-full squashfs-tools genisoimage
  macOS:          brew install p7zip squashfs cdrtools"
fi

[ -f "$PLAYER_BIN" ] || die "sonix_player is not next to this script."

ASSETS_DIR="$SCRIPT_DIR/assets"
[ -d "$ASSETS_DIR" ] || die "there is no assets folder next to this script."

# Which models can be built at all. A stock firmware that is not here is not an
# error -- it is a model this person does not own.
BUILDABLE=""
for entry in "${MODELS[@]}"; do
	IFS='|' read -r m_dir m_src m_out m_name <<< "$entry"
	if [ ! -d "$ASSETS_DIR/$m_dir" ]; then
		warn "assets/$m_dir is missing: $m_name will be skipped."
		continue
	fi
	if [ ! -f "$SCRIPT_DIR/$m_src" ]; then
		warn "$m_src is not next to this script: $m_name will be skipped."
		continue
	fi
	[ -f "$KERNEL_DIR/xImage-$m_dir" ] || die "there is no kernel/xImage-$m_dir for $m_name."
	BUILDABLE="$BUILDABLE$entry
"
	say "    $m_name: $m_src -> $m_out"
done

[ -n "$BUILDABLE" ] || die "no stock firmware to start from. Put at least one of
  r3proii_original.upt / r1_original.upt next to this script."

BINARY_STAMP="$(get_stamp "$PLAYER_BIN")"
BUILD_STAMP="$BINARY_STAMP"
# Anything not built by the release workflow (RELEASE_BUILD=1) is a development
# build: build_version says so, and which commit of this tree it was packed from
# -- with -dirty when there were uncommitted changes -- ahead of the usual time
# stamp. That is the commit checked out now, which is the one sonix_player was
# built from only when it was built from this same checkout without changes.
if [ "${RELEASE_BUILD:-0}" != "1" ]; then
	SHA="$(git -C "$SCRIPT_DIR" rev-parse --short HEAD 2>/dev/null || true)"
	if [ -n "$SHA" ]; then
		git -C "$SCRIPT_DIR" diff --quiet HEAD 2>/dev/null || SHA="$SHA-dirty"
		BUILD_STAMP="dev-$SHA-$BINARY_STAMP"
	else
		BUILD_STAMP="dev-$BINARY_STAMP"
	fi
fi
TODAY="$(date +%d%m%Y)"
say "    binary:  sonix_player, $(get_size "$PLAYER_BIN") bytes, built $BINARY_STAMP"
if [ "${BINARY_STAMP:0:8}" != "$TODAY" ]; then
	warn "sonix_player was not built today; build_version will still say when it was."
fi

# sonix_launch has to be a 32-bit little-endian MIPS executable: the launcher
# execs it, and a busybox shell that cannot exec it exits without starting the
# player. The first 20 bytes of the ELF header say so.
if [ -f "$LAUNCH_BIN" ]; then
	ELF_HEAD="$(od -An -tx1 -N20 "$LAUNCH_BIN" | tr -d ' \n')"
	[ "${ELF_HEAD:0:12}" = "7f454c460101" ] && [ "${ELF_HEAD:32:8}" = "02000800" ] ||
		die "sonix_launch is not a 32-bit little-endian MIPS executable.
	  It is built by Buildroot (sonix-tree: ./build_rootfs.sh)."
	say "    launch:  sonix_launch, $(get_size "$LAUNCH_BIN") bytes"
else
	warn "sonix_launch is not next to this script: the launcher keeps its shell for the whole session."
fi

# sonix_logo too: S11jpeg_display_shell and the player run it, so without it
# there is no boot logo.
[ -f "$LOGO_BIN" ] || die "sonix_logo is not next to this script.
	  It is built by Buildroot (sonix-tree: ./build_rootfs.sh)."
ELF_HEAD="$(od -An -tx1 -N20 "$LOGO_BIN" | tr -d ' \n')"
[ "${ELF_HEAD:0:12}" = "7f454c460101" ] && [ "${ELF_HEAD:32:8}" = "02000800" ] ||
	die "sonix_logo is not a 32-bit little-endian MIPS executable.
	  It is built by Buildroot (sonix-tree: ./build_rootfs.sh)."
say "    logo:    sonix_logo, $(get_size "$LOGO_BIN") bytes"
say ""

# ==========================================================================
# One image, start to finish
# ==========================================================================
# Called once per model. Everything it touches -- the work folder, the unpacked
# rootfs -- is torn down by cleanup() before the next model starts, so the two
# builds cannot see each other's files.
build_one() {
	local MODEL_DIR="$1" MODEL_NAME="$2"
	local SOURCE_UPT="$SCRIPT_DIR/$3" OUTPUT_UPT="$SCRIPT_DIR/$4"
	local STOCK_DIR="$WORK_DIR/stock-root" pattern path rel copied=0

	say "${YELLOW}###############################################${NC}"
	say "${YELLOW}###   $MODEL_NAME${NC}"
	say "${YELLOW}###############################################${NC}"
	say ""

	# ==========================================================================
	# 1. The stock firmware
	# ==========================================================================
	# Unpacked for its package (ota_v0/, which the image is written back into)
	# and for the files STOCK_FILES names; its root fs is not used otherwise.
	step "[$MODEL_NAME] unpacking $(basename "$SOURCE_UPT")"

	rm -rf "$WORK_DIR" "$SQUASH_DIR" "$MERGED_SQUASHFS"
	mkdir -p "$WORK_DIR"

	7z x "$SOURCE_UPT" -o"$WORK_DIR" -y > /dev/null

	[ -d "$OTA_DIR" ] || die "there is no ota_v0 folder inside the .upt: not a firmware of this kind."

	( cd "$OTA_DIR" && cat rootfs.squashfs.* ) > "$MERGED_SQUASHFS"
	unsquashfs -f -d "$STOCK_DIR" "$MERGED_SQUASHFS" > /dev/null
	rm -f "$MERGED_SQUASHFS"

	# The stock images go now: what gets written back must not sit next to
	# what it replaces, or the image ends up carrying both.
	rm -f "$OTA_DIR/ota_md5_rootfs.squashfs."* "$OTA_DIR/rootfs."* \
		"$OTA_DIR/ota_md5_xImage."* "$OTA_DIR/xImage."*
	say ""

	# ==========================================================================
	# 1b. The root fs, with the stock firmware's own files
	# ==========================================================================
	step "[$MODEL_NAME] the root fs: $(basename "$BASE_ROOTFS"), with the stock firmware's own files"
	mkdir -p "$SQUASH_DIR"
	tar -xf "$BASE_ROOTFS" -C "$SQUASH_DIR" || die "cannot unpack $BASE_ROOTFS"
	[ -f "$SQUASH_DIR/$INIT_SCRIPT" ] || die "$(basename "$BASE_ROOTFS") has no $INIT_SCRIPT: not sonix-tree's root fs."

	for pattern in "${STOCK_FILES[@]}"; do
		# the pattern expands inside the stock root fs; no match leaves it as it is
		for path in "$STOCK_DIR"/$pattern; do
			[ -e "$path" ] || continue
			rel="${path#"$STOCK_DIR"/}"
			rm -rf "${SQUASH_DIR:?}/$rel"
			mkdir -p "$(dirname "$SQUASH_DIR/$rel")"
			cp -a "$path" "$SQUASH_DIR/$rel"
			copied=$((copied + 1))
		done
	done
	say "    $copied files and folders copied from the stock firmware"

	# ==========================================================================
	# 1c. The HBC3000's configuration
	# ==========================================================================
	# The open HBC3000 driver (the R3 Pro II's) loads the FPGA's configuration
	# from lib/firmware/hbc3000.fw. The configuration is HiBy's and is not in
	# the assets: it is read here out of the stock module, which is not itself
	# copied.
	if [ -f "$STOCK_DIR/$STOCK_HBC" ]; then
		command -v perl >/dev/null 2>&1 || die "perl is needed to read the stock sa_sound_hbc3000.ko."
		mkdir -p "$SQUASH_DIR/lib/firmware"
		hbc3000_firmware "$STOCK_DIR/$STOCK_HBC" "$SQUASH_DIR/lib/firmware/hbc3000.fw" ||
			die "no configuration in the stock sa_sound_hbc3000.ko."
		say "    lib/firmware/hbc3000.fw: $(wc -c < "$SQUASH_DIR/lib/firmware/hbc3000.fw" | tr -d ' ') bytes, from the stock $STOCK_HBC"
	fi

	rm -rf "$STOCK_DIR"
	say ""

	# ==========================================================================
	# 2. The binary
	# ==========================================================================
	step "[$MODEL_NAME] installing sonix_player"

	chmod 777 "$PLAYER_BIN"

	cp -f "$PLAYER_BIN" "$SQUASH_DIR/usr/bin/sonix_player"
	chmod 777 "$SQUASH_DIR/usr/bin/sonix_player"
	say "    usr/bin/sonix_player installed (777)"
	say ""

	# ==========================================================================
	# 3. The launcher and the init script
	# ==========================================================================
	# The base's $INIT_SCRIPT starts $NEW_LAUNCHER, which the assets bring
	# (step 5). Both are checked once the assets are in, in step 5b.
	grep -q "$NEW_LAUNCHER" "$SQUASH_DIR/$INIT_SCRIPT" ||
		die "$INIT_SCRIPT in the base does not start $NEW_LAUNCHER."

	# ==========================================================================
	# 5. The overlay
	# ==========================================================================
	step "[$MODEL_NAME] copying the overlay onto the root of the rootfs"

	# tar rather than cp: it merges into directories that already exist,
	# overwrites the files that clash, carries the hidden ones, and behaves the
	# same way on macOS and on Linux -- none of which is true of `cp -a` on both.
	( cd "$ASSETS_DIR/$MODEL_DIR" && tar cf - . ) | ( cd "$SQUASH_DIR" && tar xf - )

	[ -f "$SQUASH_DIR/module_driver/driver_default_init_script.sh" ] ||
		die "assets/$MODEL_DIR has no module_driver/driver_default_init_script.sh: the kernel's modules come with the assets."

	MODEL_N="$(cd "$ASSETS_DIR/$MODEL_DIR" && find . -type f | wc -l | tr -d ' ')"
	say "    $MODEL_DIR/: $MODEL_N files"

	# The streaming keys go in sealed, as streaming-keys.bin. One left in the
	# clear in the assets is not shipped: an image is unpacked by anyone who
	# downloads it. See tools/seal_streamkeys.py in sonix-player.
	PLAIN_KEYS="usr/resource/sonix/components/streaming-keys.ini"
	if [ -f "$SQUASH_DIR/$PLAIN_KEYS" ]; then
		rm -f "$SQUASH_DIR/$PLAIN_KEYS"
		warn "$MODEL_DIR/$PLAIN_KEYS is in the clear and was left out; seal it with tools/seal_streamkeys.py"
	fi
	if [ ! -f "$SQUASH_DIR/usr/resource/sonix/components/streaming-keys.bin" ]; then
		warn "no streaming-keys.bin in $MODEL_DIR: Tidal, Qobuz, podcasts, and Last.fm will be off"
	fi

	# What the other model's tree carries and this one does not. Nothing is
	# copied across and nothing fails. It is listed because the other reason
	# for the difference is having added a file to one tree and forgotten the
	# other.
	for other in "${MODELS[@]}"; do
		IFS='|' read -r o_dir o_src o_out o_name <<< "$other"
		[ "$o_dir" != "$MODEL_DIR" ] || continue
		[ -d "$ASSETS_DIR/$o_dir" ] || continue
		while IFS= read -r rel; do
			[ -n "$rel" ] || continue
			say "    only in $o_dir/: ${rel#./}"
		done < <(comm -23 \
			<(cd "$ASSETS_DIR/$o_dir" && find . -type f | sort) \
			<(cd "$ASSETS_DIR/$MODEL_DIR" && find . -type f | sort))
	done
	say ""

	# ==========================================================================
	# 5b. The modes that decide whether any of this runs
	# ==========================================================================
	#
	# After the overlay, because the overlay wins: it may carry its own copy of
	# the launcher, and tar brings the mode along with the file.
	#
	# This is not housekeeping. The init script is
	#
	#     PL01=/usr/bin/sonix_player.sh
	#     [ -f $PL01 ] && ( $PL01 & ) || echo "file <$PL01> don't exist."
	#
	# and `-f` asks whether the file EXISTS, not whether it can be run. A
	# launcher that arrives without its execute bit passes that test, fails to
	# start, takes the `&&` branch so the `||` message is never printed, and
	# leaves a device sitting on its boot logo with nothing in any log and no
	# reboot to hint at it. An assets folder that has been through a zip is
	# enough to cause it, which is why this is checked rather than assumed.
	step "[$MODEL_NAME] making the boot path executable"

	# Readable by everyone first, as the stock tree is. tar brings every mode
	# along -- the directories' too, the top one included -- so an assets folder
	# checked out under a strict umask (700 directories, 600 files) makes those
	# parts of the image readable by root alone. Some of what reads them checks
	# for "others" whoever it runs as: thttpd answers 403 "not world-readable"
	# for the Wi-Fi transfer page in a directory like that. Only read, and
	# execute where a directory or the owner already has it, is added; nothing
	# is taken away. Not through symlinks: chmod follows them, and their
	# targets are paths on the device, not in the image.
	( cd "$ASSETS_DIR/$MODEL_DIR" && find . ! -type l -print0 ) |
		( cd "$SQUASH_DIR" && xargs -0 sh -c 'for f; do [ -e "$f" ] && chmod go+rX "$f"; done; :' _ )
	say "    everything the assets added is readable by all"

	for rel in "$NEW_LAUNCHER" "$INIT_SCRIPT" usr/bin/shairport_on.sh; do
		if [ -f "$SQUASH_DIR/$rel" ]; then
			chmod 755 "$SQUASH_DIR/$rel"
			say "    $rel is 755"
		fi
	done

	# Anything else the overlay put in a directory of executables, the
	# libraries, the kernel-module scripts and the init scripts with it.
	for rel in $(cd "$ASSETS_DIR/$MODEL_DIR" && find usr/bin usr/lib module_driver etc/init.d -type f 2>/dev/null); do
		[ -f "$SQUASH_DIR/$rel" ] || continue
		chmod 755 "$SQUASH_DIR/$rel"
	done

	# The two that decide whether the player is ever started at all.
	for rel in "$NEW_LAUNCHER" "$INIT_SCRIPT"; do
		[ -x "$SQUASH_DIR/$rel" ] || die "$rel is not executable in the image.
	  Nothing would start the player and the device would sit on its boot logo."
	done
	say ""

	# ==========================================================================
	# 5c. sonix_launch
	# ==========================================================================
	#
	# The launcher execs sonix_launch just before the line that starts the
	# player, so the shell is replaced by a process of a few kB that does what
	# the rest of the script does: runs the player, then `sleep 1; reboot`. The
	# original lines stay under it and still run on a rootfs without the binary.
	if [ -f "$LAUNCH_BIN" ]; then
		step "[$MODEL_NAME] starting the player through sonix_launch"

		cp -f "$LAUNCH_BIN" "$SQUASH_DIR/usr/bin/sonix_launch"
		chmod 755 "$SQUASH_DIR/usr/bin/sonix_launch"
		say "    usr/bin/sonix_launch installed (755)"

		LAUNCHER_FILE="$SQUASH_DIR/$NEW_LAUNCHER"
		if grep -q "sonix_launch" "$LAUNCHER_FILE"; then
			say "    $NEW_LAUNCHER already calls it"
		else
			PLAYER_LINES="$(grep -c '^/usr/bin/sonix_player$' "$LAUNCHER_FILE" || true)"
			if [ "$PLAYER_LINES" = "1" ]; then
				awk '$0 == "/usr/bin/sonix_player" { print "[ -x /usr/bin/sonix_launch ] && exec /usr/bin/sonix_launch /usr/bin/sonix_player" } { print }' \
					"$LAUNCHER_FILE" > "$LAUNCHER_FILE.new"
				mv -f "$LAUNCHER_FILE.new" "$LAUNCHER_FILE"
				chmod 755 "$LAUNCHER_FILE"
				grep -q "exec /usr/bin/sonix_launch" "$LAUNCHER_FILE" || die "$NEW_LAUNCHER was not rewritten."
				say "    $NEW_LAUNCHER execs sonix_launch"
			else
				rm -f "$SQUASH_DIR/usr/bin/sonix_launch"
				warn "$NEW_LAUNCHER has $PLAYER_LINES lines that are exactly /usr/bin/sonix_player, not one:
	  left as it is, and sonix_launch not installed."
			fi
		fi
		say ""
	fi

	# ==========================================================================
	# 5d. sonix_logo
	# ==========================================================================
	#
	# The boot logo's program, which S11jpeg_display_shell (in the assets) and
	# the player call by this name.
	step "[$MODEL_NAME] installing the boot logo program"
	cp -f "$LOGO_BIN" "$SQUASH_DIR/usr/bin/sonix_logo"
	chmod 755 "$SQUASH_DIR/usr/bin/sonix_logo"
	say "    usr/bin/sonix_logo installed (755)"
	say ""

	# ==========================================================================
	# 6. The transfer page's programs
	# ==========================================================================
	# In place of the stock CGI programs, which are not copied: the player,
	# under each of their names. The player makes these links again in the
	# copy thttpd actually serves (/usr/data/share/web); these are for the
	# shipped tree, which it serves when that copy cannot be made, and which
	# is what the copy is taken from.
	step "[$MODEL_NAME] linking the transfer page's programs to the player"
	local cgi_name
	for cgi_name in "${WEB_CGI_NAMES[@]}"; do
		ln -sfn /usr/bin/sonix_player "$SQUASH_DIR/usr/share/web/$cgi_name"
	done
	say "    usr/share/web/{$(IFS=,; echo "${WEB_CGI_NAMES[*]}")} -> /usr/bin/sonix_player"
	say ""

	# ==========================================================================
	# 7. The build stamp
	# ==========================================================================
	step "[$MODEL_NAME] system-info.json"

	JSON="$SQUASH_DIR/$SYSTEM_INFO"
	[ -f "$JSON" ] || die "$SYSTEM_INFO is not in the rootfs.
	  It should come from assets/$MODEL_DIR/$SYSTEM_INFO"

	# The name in the file against the model being built. Everything the player
	# decides by model -- the panel it opens the simulator at, the .upt it will
	# accept, the converter and the serial it prints -- hangs off this one string,
	# and an image carrying the other model's name would offer that model's update
	# to a device that cannot survive it.
	FOUND_NAME="$(tr -d '\r' < "$JSON" | tr ',' '\n' | grep -i '"device-name"' | head -1 | sed -E 's/.*"device-name"[[:space:]]*:[[:space:]]*"([^"]*)".*/\1/')"
	[ -n "$FOUND_NAME" ] || die "$SYSTEM_INFO has no device-name."
	[ "$FOUND_NAME" = "$MODEL_NAME" ] || die "$SYSTEM_INFO says device-name \"$FOUND_NAME\",
	  but this is the $MODEL_NAME image. Check assets/$MODEL_DIR/$SYSTEM_INFO."
	say "    device-name = $FOUND_NAME"

	# A development build says so in OS_version too: "1.3.3" becomes "1.3.3-dev".
	# The player's update check reads only the numbers, so it still offers every
	# release above 1.3.3 and not 1.3.3 itself. Found and rewritten the same way
	# as build_version below.
	if [ "${RELEASE_BUILD:-0}" != "1" ]; then
		OS_KEY="$(grep -oE '"[Oo][Ss]_[Vv][Ee][Rr][Ss][Ii][Oo][Nn]"' "$JSON" | head -1 || true)"
		[ -n "$OS_KEY" ] || die "$SYSTEM_INFO has no OS_version key, in any case."
		if ! grep -qE "$OS_KEY[[:space:]]*:[[:space:]]*\"[^\"]*-dev\"" "$JSON"; then
			sed_file "s/($OS_KEY[[:space:]]*:[[:space:]]*\")v?([^\"]*)(\")/\\1\\2-dev\\3/" "$JSON"
		fi
		grep -qE "$OS_KEY[[:space:]]*:[[:space:]]*\"[^\"]*-dev\"" "$JSON" || die "$OS_KEY was not marked -dev."
		say "    $OS_KEY = $(grep -oE "$OS_KEY[[:space:]]*:[[:space:]]*\"[^\"]*\"" "$JSON" | head -1 | sed -E 's/.*"([^"]*)"$/\1/')"
	fi

	# Whatever case the key was written in. The player reads it case-insensitively
	# (find_nocase in src/system/device/sysinfo.c), so "Build_version" and
	# "build_version" are equally correct in the file and this has to accept the
	# same. The spelling is read out first and then used literally in the
	# substitution, because sed's case-insensitive flag is a GNU extension and this
	# has to run on macOS too.
	KEY="$(grep -oE '"[Bb][Uu][Ii][Ll][Dd]_[Vv][Ee][Rr][Ss][Ii][Oo][Nn]"' "$JSON" | head -1 || true)"
	[ -n "$KEY" ] || die "$SYSTEM_INFO has no build_version key, in any case."

	sed_file "s/($KEY[[:space:]]*:[[:space:]]*\")[^\"]*(\")/\\1$BUILD_STAMP\\2/" "$JSON"

	grep -q "\"$BUILD_STAMP\"" "$JSON" || die "$KEY was not rewritten."
	say "    $KEY = $BUILD_STAMP"
	# Only a release has to pass the release check: a development build is
	# meant to fail it, with its -dev version and dev- build_version.
	if [ "${RELEASE_BUILD:-0}" = "1" ]; then
		RELEASE_TAG=${RELEASE_TAG:-} python3 "$SCRIPT_DIR/../tools/check-release-version.py" "$JSON" \
		|| die "$SYSTEM_INFO failed the release version check."
	fi
	say ""

	# ==========================================================================
	# 8. Repack
	# ==========================================================================
	say "${YELLOW}###############################${NC}"
	say "${YELLOW}###   NEW FILESYSTEM        ###${NC}"
	say "${YELLOW}###############################${NC}"
	say ""

	step "[$MODEL_NAME] clearing macOS clutter"
	find "$SQUASH_DIR" -name '.DS_Store' -type f -delete 2>/dev/null || true
	find "$SQUASH_DIR" -name '._*' -type f -delete 2>/dev/null || true

	# Nothing this script writes belongs in the image.
	find "$SQUASH_DIR" -name '*.packer.tmp' -type f -delete 2>/dev/null || true

	ROOTFS_NEW="$OTA_DIR/rootfs.squashfs"
	KERNEL_NEW="$KERNEL_DIR/xImage-$MODEL_DIR"

	step "[$MODEL_NAME] building the filesystem"
	mksquashfs "$SQUASH_DIR" "$ROOTFS_NEW" -comp zstd -Xcompression-level 19 -all-root > /dev/null

	ORIGINAL_SUM="$(get_md5 "$ROOTFS_NEW")"
	SIZE="$(get_size "$ROOTFS_NEW")"
	say "    rootfs.squashfs: $SIZE bytes, md5 $ORIGINAL_SUM (max $ROOTFS_MAX)"
	[ "$SIZE" -le "$ROOTFS_MAX" ] ||
		die "rootfs.squashfs is $SIZE bytes, $((SIZE - ROOTFS_MAX)) more than the $ROOTFS_MAX-byte rootfs partition."

	step "[$MODEL_NAME] updating ota_update.in"
	X_SIZE="$(get_size "$KERNEL_NEW")"
	X_MD5="$(get_md5 "$KERNEL_NEW")"
	[ "$X_SIZE" -le "$KERNEL_MAX" ] ||
		die "kernel/xImage-$MODEL_DIR is $X_SIZE bytes, $((X_SIZE - KERNEL_MAX)) more than the $KERNEL_MAX-byte kernel partition."
	say "    xImage: kernel/xImage-$MODEL_DIR, $X_SIZE bytes, md5 $X_MD5 (max: $KERNEL_MAX bytes)"

	cat > "$OTA_DIR/ota_update.in" <<-EOF
	ota_version=0

	img_type=kernel
	img_name=xImage
	img_size=$X_SIZE
	img_md5=$X_MD5

	img_type=rootfs
	img_name=rootfs.squashfs
	img_size=$SIZE
	img_md5=$ORIGINAL_SUM
	EOF

	step "[$MODEL_NAME] splitting into chunks and building the md5 chains"
	write_chunks rootfs.squashfs "$ROOTFS_NEW"
	cp "$KERNEL_NEW" "$OTA_DIR/xImage"
	write_chunks xImage "$OTA_DIR/xImage"
	say ""

	# ==========================================================================
	# 9. The image
	# ==========================================================================
	say "${YELLOW}###############################${NC}"
	say "${YELLOW}###   FIRMWARE IMAGE        ###${NC}"
	say "${YELLOW}###############################${NC}"
	say ""

	step "[$MODEL_NAME] writing $(basename "$OUTPUT_UPT")"
	rm -f "$OUTPUT_UPT"
	"$ISO_TOOL" -o "$OUTPUT_UPT" -J -r "$WORK_DIR" > /dev/null 2>&1

	[ -f "$OUTPUT_UPT" ] || die "the image was not written."

	cleanup

	say "  $OUTPUT_UPT"
	say "  $(get_size "$OUTPUT_UPT") bytes, build_version $BUILD_STAMP"
	say ""
}

# ==========================================================================
# Every model that can be built
# ==========================================================================
while IFS='|' read -r m_dir m_src m_out m_name; do
	[ -n "$m_dir" ] || continue
	build_one "$m_dir" "$m_name" "$m_src" "$m_out"
done <<< "$BUILDABLE"

say "${GREEN}#############################${NC}"
say "${GREEN}###   DONE                ###${NC}"
say "${GREEN}#############################${NC}"
say ""
say "${GREEN}  Ready to be copied to the SD card.${NC}"
say ""
