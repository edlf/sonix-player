#!/bin/sh

INTERFACE=wlan0
WPA_CONF_DEFAULT=/etc/wpa_supplicant_default.conf
WPA_CONF=/data/wpa_supplicant.conf
HOSTNAME_FILE="/usr/resource/hostname"

# On an R1 with the AIC8800 (r1_wireless_select.sh), HiBy's sys_server, which
# runs this script, looks for /run/aic_wifi_ready, as the stock script leaves
# it once Wi-Fi is up. Already up, there is nothing to do, as there.
AIC_GATE=/run/aic_combo_power_gate
AIC_READY=/run/aic_wifi_ready
if [ -f $AIC_GATE ]; then
    if [ -f $AIC_READY ] && [ -d /sys/class/net/$INTERFACE ] &&
        wpa_cli -i $INTERFACE ping 2>/dev/null | grep -q '^PONG$'; then
        exit 0
    fi
    rm -f $AIC_READY
fi

# stop already exist process
killall udhcpc > /dev/null
killall wpa_supplicant > /dev/null
/usr/bin/wlbt-wifi up || exit 1

# wpa_supplicant config file
if [ ! -f "$WPA_CONF" ]; then
    cp $WPA_CONF_DEFAULT $WPA_CONF
fi

HOSTNAME=HiBy_Music

if [ -f "$HOSTNAME_FILE" ]
then
	HOSTNAME=`cat /usr/resource/hostname`
fi

nvram_patch=`sa_config bcmpatch_path /firmware/nvram_patch.txt`
fw_patch=`sa_config bcmpatch_path /firmware/fw_patch.txt`

if [ -f "$nvram_patch" ]; then
    echo $nvram_patch
    echo $nvram_patch > /sys/module/bcmdhd/parameters/nvram_path
fi

if [ -f "$fw_patch" ]; then
    echo $fw_patch
    echo $fw_patch > /sys/module/bcmdhd/parameters/firmware_path
fi

ifconfig $INTERFACE up
wpa_supplicant -Dnl80211 -i$INTERFACE -c$WPA_CONF -B
usleep 1300000
echo $HOSTNAME
udhcpc -b -i $INTERFACE -q -x hostname:$HOSTNAME &

if [ -f $AIC_GATE ]; then
    echo 1 > $AIC_READY
    echo "[AIC_POWER] wifi ready"
fi

exit 0

