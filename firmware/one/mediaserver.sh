#!/system/bin/sh
export LD_PRELOAD=/system/lib/libyst1route.so
exec /system/bin/mediaserver.real "$@"
