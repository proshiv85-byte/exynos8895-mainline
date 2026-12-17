#!/system/bin/sh
# mainline test boot, after sys.boot_completed: the ROM ships
# Launcher3/SystemUI only verify-compiled. AOT-compile the always-visible apps, then restart
# them: ART only maps the new code when a process starts (SystemUI comes back by itself).
# no NFC driver on mainline: the NFC service crashed every 90 s enabling the chip
[ "$(pm list packages -d com.android.nfc)" ] || pm disable com.android.nfc >/dev/null 2>&1
# once per ROM build: /data keeps the compiled code
done=/data/local/mainline-compiled
[ "$(cat $done 2>/dev/null)" = "$(getprop ro.build.fingerprint)" ] && exit 0
for p in com.android.systemui com.android.launcher3 com.android.settings com.android.inputmethod.latin; do
	cmd package compile -m speed -f "$p" >/dev/null 2>&1 &
done
wait
am force-stop com.android.launcher3
am force-stop com.android.inputmethod.latin
kill "$(pidof com.android.systemui)"
getprop ro.build.fingerprint > $done
log -t mainline-postboot "apps compiled (speed) and restarted"
