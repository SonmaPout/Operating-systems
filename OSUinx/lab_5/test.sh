#!/bin/sh

DEV=/dev/zblk0
SIZE_MIB=64
BYTES=$((SIZE_MIB * 1024 * 1024))
fail=0

[ "$(id -u)" -eq 0 ] || { echo "нужны права root (sudo sh test.sh)"; exit 1; }
[ -f ./zblk.ko ] || { echo "нет zblk.ko: сначала выполните make"; exit 1; }

check() {
    desc=$1; shift
    if "$@" >/dev/null 2>&1; then echo "ok    $desc"; else echo "FAIL  $desc"; fail=1; fi
}
fails() {
    desc=$1; shift
    if "$@" >/dev/null 2>&1; then echo "FAIL  $desc"; fail=1; else echo "ok    $desc"; fi
}

grep -q '^zblk ' /proc/modules && rmmod zblk
insmod ./zblk.ko size_mib=$SIZE_MIB || { echo "insmod не удался (см. dmesg | tail)"; exit 1; }

i=0
while [ ! -b "$DEV" ] && [ "$i" -lt 50 ]; do sleep 0.1; i=$((i + 1)); done

check  "устройство $DEV существует и является блочным" test -b "$DEV"
check  "major зарегистрирован в /proc/devices"          grep -q ' zblk$' /proc/devices
check  "размер равен $BYTES байт" test "$(blockdev --getsize64 "$DEV")" -eq "$BYTES"
check  "устройство помечено только для чтения (ro=1)"   test "$(blockdev --getro "$DEV")" = 1

check  "весь диск читается как нули (через кэш страниц)" \
    sh -c "dd if=$DEV bs=1M count=$SIZE_MIB 2>/dev/null | cmp -n $BYTES - /dev/zero"
check  "чтение с O_DIRECT (напрямую в буфер пользователя)" \
    sh -c "dd if=$DEV iflag=direct bs=1M count=8 2>/dev/null | cmp -n 8388608 - /dev/zero"
check  "чтение с неровного смещения и малыми блоками" \
    sh -c "dd if=$DEV bs=1 skip=12345 count=1000 2>/dev/null | cmp -n 1000 - /dev/zero"
check  "чтение последнего сектора" \
    sh -c "dd if=$DEV bs=512 skip=$((BYTES / 512 - 1)) count=1 2>/dev/null | cmp -n 512 - /dev/zero"

fails  "запись dd отвергается"              dd if=/dev/zero of="$DEV" bs=512 count=1
fails  "запись через shell отвергается"     sh -c "echo test > $DEV"

rmmod zblk
check  "после rmmod файл устройства исчез" sh -c "sleep 0.5; [ ! -e $DEV ]"

if [ "$fail" -eq 0 ]; then echo; echo "ВСЕ ПРОВЕРКИ ПРОЙДЕНЫ"; else echo; echo "ЕСТЬ ОШИБКИ"; fi
exit "$fail"
