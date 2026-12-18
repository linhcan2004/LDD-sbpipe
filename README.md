# sbpipe - character device kiểu pipe (BTL môn Lập trình điều khiển thiết bị)

Nguyễn Tuấn Linh - 23020831 - ELT3297_1

`sbpipe.ko` phát triển từ `simplebuf` (Lecture 9, step12.c): hai thiết bị
`/dev/sbpipe0`, `/dev/sbpipe1`, mỗi thiết bị một ring buffer `capacity` byte,
một mutex và hai wait queue (đọc / ghi).

## Cấu trúc thư mục

| Đường dẫn | Nội dung |
|---|---|
| `sbpipe.c` | driver |
| `Makefile` | biên dịch module, bộ test, hai bản driver lỗi; `make send` chép sang QEMU |
| `run_tests.sh` | chạy toàn bộ bộ test, mã thoát 0 khi tất cả đạt |
| `tests/sbtest.c` | test chức năng T01-T13 (mỗi lần chạy một test) |
| `tests/stress.c` | T15 (4 ghi / 4 đọc, bản ghi tự kiểm) và T16 (dòng byte) |
| `broken/nolock/sbpipe.c` | bản lỗi 1: read()/write() không lấy lock |
| `broken/sleeplock/sbpipe.c` | bản lỗi 2: write() ngủ khi đang giữ lock |
| `logs/` | log lần chạy test cuối và dmesg |

## Nền tảng

QEMU x86-64, 4 CPU, rootfs Ubuntu, kernel Ubuntu `7.0.0-44-generic`.
Biên dịch trên máy host (WSL Ubuntu 24.04) với header của kernel đó.

## Biên dịch và chép sang máy ảo

```sh
make            # sbpipe.ko, tests/sbtest, tests/stress, broken/*/sbpipe.ko
make send       # chép sang ~/sbpipe trong máy ảo (ssh cổng 2222)
```

## Nạp module (trong máy ảo)

```sh
sudo insmod sbpipe.ko                 # capacity mặc định 4096
sudo insmod sbpipe.ko capacity=128 trace=1
ls -l /dev/sbpipe*
sudo rmmod sbpipe
```

`capacity` phải trong khoảng 64 .. 65536, ngoài khoảng đó insmod báo lỗi.

## Chạy bộ test (trong máy ảo)

```sh
sudo ./run_tests.sh                           # driver thật, stress 60 s
sudo ./run_tests.sh sbpipe.ko 10              # stress 10 s để thử nhanh
sudo ./run_tests.sh broken/nolock/sbpipe.ko   # phải có test FAIL
sudo ./run_tests.sh broken/sleeplock/sbpipe.ko
```

Kết quả ghi ra `logs/test.log` và `logs/dmesg.log`. Sau mỗi test script đọc
dmesg; có Oops, BUG, WARNING hay Call Trace thì test đó tính là không đạt.

## Danh sách test

| Mã | Kiểm tra |
|---|---|
| T00 | insmod: major động, tự tạo /dev/sbpipe0..1 và /sys/class/sbpipe |
| T01 | read() có dữ liệu: byte cũ nhất trước, đọc xong bị xóa |
| T02 | read() buffer rỗng, còn writer: ngủ đến khi có dữ liệu |
| T03 | read() buffer rỗng, không còn writer: trả về 0 |
| T04 | write() còn chỗ: lưu nhiều nhất có thể, trả về số byte |
| T05 | write() buffer đầy: ngủ đến khi reader giải phóng chỗ |
| T06 | write() <= 64 byte: lưu trọn một lần |
| T07 | O_NONBLOCK: trả về EAGAIN thay vì ngủ |
| T08 | tín hiệu khi đang ngủ: -ERESTARTSYS (chương trình nhận EINTR) |
| T09 | con trỏ user sai: EFAULT, buffer không đổi |
| T10 | poll(): POLLIN khi có dữ liệu, POLLOUT khi còn chỗ, đánh thức đúng |
| T11 | rmmod bị từ chối khi còn file mở; gỡ xong không còn gì |
| T12 | stream: lseek/pread/pwrite trả về ESPIPE |
| T13 | hai thiết bị không dùng chung trạng thái |
| T14 | tham số capacity: kiểm tra khi nạp, ring đúng kích thước |
| T15 | stress 4 ghi / 4 đọc, 60 s: mỗi bản ghi đọc đúng một lần, không trộn |
| T16 | 1 ghi / 1 đọc kích thước ngẫu nhiên: dòng byte đúng thứ tự |
| T17 | dmesg không có Oops/BUG/WARNING trong cả lần chạy |
