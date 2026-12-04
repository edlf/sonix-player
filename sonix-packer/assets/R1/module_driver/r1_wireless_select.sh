#!/bin/sh
#
# The R1 comes with one of two Wi-Fi/Bluetooth chips, and the SoC says which:
#
#   X1600E   id 0x0a00   BCM43438 (AW-NB372SM or AP6212A)
#   X1600EN  id 0x4a00   AIC8800D80 ("AIC8800D40")
#   X1600HN  id 0x4900   AIC8800D80
#
# HiBy's script, with the open drivers in place of the stock ones: the BCM chip
# gets bcm_wlbt_power (brcmfmac is loaded by wlbt-wifi when Wi-Fi goes on),
# the AIC chip aic8800_bsp.r1, which loads aic8800_bsp and aic8800_btlpm in the
# background (aic8800_fdrv is loaded by wlbt-wifi too). The choice is left in
# /run/r1_wireless_type for the init scripts and wlbt-wifi.

soc_id_file=/sys/module/axp2101/parameters/detected_soc_id
soc_valid_file=/sys/module/axp2101/parameters/detected_soc_id_valid

r1_wireless_log()
{
	echo "R1 wireless: $*"
	echo "R1 wireless: $*" > /dev/kmsg 2>/dev/null
}

r1_wireless_run()
{
	if ! sh "$1"; then
		r1_wireless_log "load failed: $1"
		return 1
	fi
	return 0
}

soc_id=
soc_valid=
[ -r "$soc_id_file" ] && soc_id=$(cat "$soc_id_file")
[ -r "$soc_valid_file" ] && soc_valid=$(cat "$soc_valid_file")

case "$soc_valid" in
	Y|y|1)
		;;
	*)
		r1_wireless_log "SoC ID unavailable, fallback=BCM"
		soc_id=
		;;
esac

case "$soc_id" in
	2560|0x0A00|0x0a00)
		wireless_type=bcm
		r1_wireless_log "SoC=X1600E id=0x0a00 select=BCM"
		;;
	18944|0x4A00|0x4a00)
		wireless_type=aic
		r1_wireless_log "SoC=X1600EN id=0x4a00 select=AIC8800D40"
		;;
	18688|0x4900)
		wireless_type=aic
		r1_wireless_log "SoC=X1600HN id=0x4900 select=AIC8800D40"
		;;
	*)
		wireless_type=bcm
		if [ -n "$soc_id" ]; then
			r1_wireless_log "unknown SoC id=$soc_id, fallback=BCM"
		fi
		;;
esac

mkdir -p /run
echo "$wireless_type" > /run/r1_wireless_type

if [ "$wireless_type" = "aic" ]; then
	r1_wireless_run aic8800_bsp.r1 || exit 1
else
	r1_wireless_run bcm_wlbt_power.sh || exit 1
fi

r1_wireless_log "load complete: $wireless_type"
exit 0
