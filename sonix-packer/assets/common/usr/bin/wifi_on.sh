#!/bin/sh

#
# wifi_on.sh -- Wi-Fi up and connected as /usr/data/wpa_supplicant.conf says,
# with an address from DHCP. Run by Sonix Player.

INTERFACE=wlan0
# Written by wifi_mac.sh (through wlbt-wifi up) when there is none.
WPA_CONF=/usr/data/wpa_supplicant.conf
HOSTNAME_FILE=/usr/resource/hostname

# On an R1 with the AIC8800 (r1_wireless_select.sh), /run/aic_wifi_ready says
# Wi-Fi is up. Already up, there is nothing to do.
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

HOSTNAME=HiBy_Music
[ -f $HOSTNAME_FILE ] && HOSTNAME=$(cat $HOSTNAME_FILE)

ifconfig $INTERFACE up
wpa_supplicant -Dnl80211 -i$INTERFACE -c$WPA_CONF -B
sleep 1.3
echo "$HOSTNAME"
udhcpc -b -i $INTERFACE -q -x hostname:"$HOSTNAME" &

if [ -f $AIC_GATE ]; then
    echo 1 > $AIC_READY
    echo "[AIC_POWER] wifi ready"
fi

exit 0

