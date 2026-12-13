#!/bin/sh

ulimit -s 1024
export MALLOC_ARENA_MAX=1

# Runs the player: through sonix_launch, which replaces this shell and reboots
# when the player exits; without it, here, and the lines at the end reboot.
run_player() {
    [ -x /usr/bin/sonix_launch ] && exec /usr/bin/sonix_launch "$1"
    "$1"
}

killall    sonix_player >/dev/null 2>&1
killall -9 sonix_player >/dev/null 2>&1

if [ -f "/usr/bin/batd" ]; then
    killall    batd >/dev/null 2>&1
    killall -9 batd >/dev/null 2>&1
    #/usr/bin/batd -v -s -t5 -o /mnt/sd_0/batlog.txt &
fi

# `/usr/data/copy-from-sd0` file is a flag to enable copying sonix_player off
# of the SD card, and running that player persistantly (as long as the flag is
# enabled)
#
# if flag is set, mount SD card, check for a file called sonix_player, copy it
# out to the device storage, then launch that binary instead of the one that's
# installed
#
# Mounts the microSD card on /mnt/sd_0. Its node is not fixed: the card's
# block device takes its host's number, and on the R1 and R3 Pro II the SDIO
# Wi-Fi host comes first, so on 6.x kernels the card is mmcblk1 (it was mmcblk0
# on HiBy's 4.4). A card with a partition table is mmcblk*p1, one formatted
# whole-disk the disk itself -- the same list the player tries (system.c). The
# card may also not be detected yet this early in the boot, so this waits up to
# 3 s for a node to show up.
mount_sd() {
    for try in 1 2 3 4; do
        for dev in /dev/mmcblk1p1 /dev/mmcblk0p1 /dev/mmcblk1 /dev/mmcblk0; do
            [ -b "$dev" ] && mount "$dev" /mnt/sd_0 2>/dev/null && return 0
        done
        [ "$try" -lt 4 ] && sleep 1
    done
    echo "sonix_player.sh: no microSD card to mount" >&2
    return 1
}

if [ -f /usr/data/copy-from-sd0 ] &&
   mount_sd &&
   [ -f /mnt/sd_0/sonix_player ] &&
   cp /mnt/sd_0/sonix_player /tmp/sonix_player &&
   umount /mnt/sd_0; then

    # start the player copied from from sd0
    chmod +x /tmp/sonix_player
    run_player /tmp/sonix_player
else
    # ensure sd0 is not mounted before starting the player
    if mountpoint -q /mnt/sd_0; then
        umount /mnt/sd_0
    fi

    # start original player
    run_player /usr/bin/sonix_player
fi

sleep 1
reboot
