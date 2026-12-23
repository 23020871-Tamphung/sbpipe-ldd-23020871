# sbpipe — Concurrent Stream Character Pipe Driver

Bài tập lớn cuối học phần **Lập trình điều khiển thiết bị (ELT3297)** — Trường Đại học Công nghệ, ĐHQGHN.
- **Sinh viên thực hiện:** Phùng Khắc Tâm — **MSV:** 23020871 — **Lớp:** K68E-CE1
- **Giảng viên hướng dẫn:** TS. Hoàng Gia Hưng

## 1. Nền tảng thực thi
- **Host biên dịch:** Ubuntu WSL2 (`gcc-15`)
- **Máy ảo kiểm thử:** QEMU x86-64 (`uetsys`), **2 vCPU (`-smp 2`)**
- **Kernel:** `5.15.163-edu` (`vermagic: 5.15.163-edu SMP mod_unload`)

## 2. Cấu trúc thư mục
- `sbpipe.c`: Character device driver (2 node `/dev/sbpipe0`, `/dev/sbpipe1`, ring buffer động `capacity` mặc định 4096 byte, `spin_lock_irqsave` + `read_mutex`, `wait_queue`, `O_NONBLOCK`, `poll()`, `stream_open()`).
- `Makefile`: Biên dịch out-of-tree kernel module `sbpipe.ko`.
- `tests/test_basic.c`: Bộ test cơ bản đơn luồng.
- `tests/test_concurrent.c`: Stress test 4 writer + 4 reader với bản tin 64 byte.
- `run_tests.sh`: Script tự động nạp module, chạy toàn bộ test, kiểm tra `rmmod` và rà soát `dmesg`.

## 3. Biên dịch & Chạy kiểm thử
```bash
make clean && make
gcc-15 -static -std=gnu11 -O2 -Wall -Wextra -o tests/test_basic tests/test_basic.c
gcc-15 -static -std=gnu11 -O2 -Wall -Wextra -pthread -o tests/test_concurrent tests/test_concurrent.c
# Chuyển sbpipe.ko, tests/test_basic, tests/test_concurrent, run_tests.sh sang QEMU rồi chạy:
./run_tests.sh ~/sbpipe.ko 60
```
