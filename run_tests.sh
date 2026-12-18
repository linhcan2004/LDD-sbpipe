#!/bin/sh
# ELT3297: sbpipe - run every test case, exit 0 only if all pass
#   sudo ./run_tests.sh                           the real driver, stress 60 s
#   sudo ./run_tests.sh sbpipe.ko 10              stress 10 s only (a quick try)
#   sudo ./run_tests.sh broken/nolock/sbpipe.ko   a driver that must fail

KO=${1:-sbpipe.ko}
SECS=${2:-60}
LOG=logs/test.log
DMESG=logs/dmesg.log
BAD='Oops|BUG|WARNING|Call Trace'
failed=""

# run ID command...: keep the output, then check what the kernel said
run() {
	id=$1
	shift
	"$@" > logs/out 2>&1
	rc=$?
	cat logs/out | tee -a $LOG
	dmesg -c > logs/kernel
	cat logs/kernel >> $DMESG
	if grep -qE "$BAD" logs/kernel; then
		echo "    dmesg co loi kernel khi chay $id" | tee -a $LOG
		rc=1
	fi
	if [ $rc -eq 124 ] || [ $rc -eq 143 ]; then
		echo "    $id bi treo, timeout phai dung lai" | tee -a $LOG
	fi
	if [ $rc -ne 0 ]; then
		echo "$id FAIL" | tee -a $LOG
		failed="$failed $id"
	fi
}

# T00: insmod - dynamic major, both nodes and the class appear by themselves
t00() {
	echo "T00 insmod: major dong, /dev/sbpipe0..1 va class tu tao"
	insmod $KO || return 1
	grep sbpipe /proc/devices
	ls -l /dev/sbpipe0 /dev/sbpipe1 || return 1
	ls -d /sys/class/sbpipe || return 1
	echo "    capacity = $(cat /sys/module/sbpipe/parameters/capacity)"
	echo "T00 PASS"
}

# T14: capacity is a module parameter, checked at load
t14() {
	echo "T14 tham so capacity: kiem tra khi nap, ring dung kich thuoc"
	rmmod sbpipe
	if insmod $KO capacity=10; then
		echo "    capacity=10 phai bi tu choi"
		rmmod sbpipe
		insmod $KO
		return 1
	fi
	insmod $KO capacity=128 || return 1
	echo "    capacity = $(cat /sys/module/sbpipe/parameters/capacity)"
	ok=1
	timeout 30 tests/sbtest T04 || ok=0
	timeout 30 tests/sbtest T06 || ok=0
	rmmod sbpipe
	insmod $KO			# back to 4096 for the other tests
	[ $ok -eq 1 ] || return 1
	echo "T14 PASS"
}

# T11: rmmod is refused while a file is open; afterwards nothing is left
t11() {
	echo "T11 rmmod khi con file mo bi tu choi; dong het thi go sach"
	exec 3< /dev/sbpipe0
	if rmmod sbpipe; then
		echo "    rmmod van go duoc khi con file mo"
		exec 3<&-
		return 1
	fi
	echo "    rmmod bi tu choi khi fd 3 con mo"
	exec 3<&-
	rmmod sbpipe || return 1
	left=0
	for f in /dev/sbpipe0 /dev/sbpipe1 /sys/class/sbpipe /sys/module/sbpipe; do
		if [ -e $f ]; then
			echo "    van con $f"
			left=1
		fi
	done
	if grep -q sbpipe /proc/devices; then
		echo "    van con trong /proc/devices"
		left=1
	fi
	[ $left -eq 0 ] || return 1
	echo "    rmmod xong khong con gi"
	echo "T11 PASS"
}

# T17: no Oops, BUG or WARNING in the whole run
t17() {
	echo "T17 dmesg khong co Oops/BUG/WARNING trong ca lan chay"
	n=$(grep -cE "$BAD" $DMESG)
	echo "    $n dong loi trong $DMESG"
	[ $n -eq 0 ] || return 1
	echo "T17 PASS"
}

if [ $(id -u) -ne 0 ]; then
	echo "can chay bang sudo"
	exit 2
fi
mkdir -p logs
rm -f $LOG $DMESG
rmmod sbpipe 2> /dev/null
dmesg -c > /dev/null			# from here on, every kernel line is ours

echo "sbpipe test, $(date)" | tee -a $LOG
echo "kernel $(uname -r), $(nproc) CPU, module $KO" | tee -a $LOG

run T00 t00
for id in T01 T02 T03 T04 T05 T06 T07 T08 T09 T10 T12 T13; do
	run $id timeout 30 tests/sbtest $id
done
run T14 t14
echo "T15 chay khoang $SECS s, doi mot chut"
run T15 timeout $((SECS + 60)) tests/stress rec $SECS
echo "T16 chay khoang 20 s"
run T16 timeout 90 tests/stress stream 20
run T11 t11
run T17 t17

if [ -z "$failed" ]; then
	echo "18 truong hop PASS" | tee -a $LOG
	exit 0
fi
echo "FAIL:$failed" | tee -a $LOG
exit 1
