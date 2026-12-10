#!/system/bin/sh
# Restart openstationd in the kernel SELinux domain: a daemon started from an
# adb shell lands in u:r:su:s0, where the mic/audio service never opens and
# Alice stops hearing. runcon around /system/bin/sh is required (runcon on the
# binary alone is denied).
export LD_LIBRARY_PATH=/data/local/openstation/lib:/vendor/lib64:/system/lib64
kill $(pidof openstationd) 2>/dev/null
sleep 2
runcon u:r:kernel:s0 /system/bin/sh -c "exec /data/local/openstation/openstationd --daemon" &