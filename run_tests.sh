#!/usr/bin/env bash
set -euo pipefail

MODULE_PATH="${1:-$HOME/sbpipe.ko}"
DURATION="${2:-60}"
DEV0="/dev/sbpipe0"
DEV1="/dev/sbpipe1"
DMESG_LOG="dmesg_sbpipe.log"
STRESS_LOG="stress_test.log"

echo "=== [1/5] Kiem tra nen tang ==="
echo "Kernel: $(uname -r)"
echo "CPU:    $(nproc)"

echo "=== [2/5] Nap module $MODULE_PATH ==="
if lsmod | grep -q '^sbpipe'; then
    sudo rmmod sbpipe || true
fi
sudo insmod "$MODULE_PATH"
sudo chown "$(id -u):$(id -g)" "$DEV0" "$DEV1"
sudo chmod 660 "$DEV0" "$DEV1"
ls -l "$DEV0" "$DEV1"

echo "=== [3/5] Chay test_basic ==="
./tests/test_basic

echo "=== [4/5] Chay test_concurrent ${DURATION}s (4W+4R) ==="
./tests/test_concurrent "$DURATION" | tee "$STRESS_LOG"

echo "=== [5/5] Kiem tra rmmod khi dang mo va go sach module ==="
sleep 5 < "$DEV0" &
PID=$!
sleep 1
if sudo rmmod sbpipe 2>/dev/null; then
    echo "FAIL: rmmod thanh cong khi van con file mo!"
    wait "$PID" || true
    exit 1
else
    echo "PASS: rmmod bi tu choi khi con file mo"
fi
wait "$PID" || true
sudo rmmod sbpipe
echo "PASS: Module da go sach"

echo "=== Kiem tra dmesg (khong co Oops/BUG/WARNING) ==="
sudo dmesg | grep -E "sbpipe|Oops|BUG|WARNING" > "$DMESG_LOG" || true
if grep -qE "Oops|BUG|WARNING" "$DMESG_LOG"; then
    echo "FAIL: Phat hien Oops/BUG/WARNING trong dmesg!"
    cat "$DMESG_LOG"
    exit 1
fi
echo "=== TAT CA TEST DEU PASS (exit 0) ==="
exit 0
