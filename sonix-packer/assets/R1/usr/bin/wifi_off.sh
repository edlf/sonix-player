#!/bin/sh

INTERFACE=wlan0

# sys_server's sign that Wi-Fi is up (see wifi_on.sh); wlbt-wifi down clears
# it too, with the driver.
rm -f /run/aic_wifi_ready

# stop already exist process
killall udhcpc > /dev/null
killall wpa_supplicant > /dev/null

ifconfig $INTERFACE down

/usr/bin/wlbt-wifi down

exit 0

