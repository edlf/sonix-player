/*
 * bt_uart_setup.c - sets the Bluetooth UART up before hciattach attaches it,
 * in place of AIC's closed bt_test that HiBy shipped.
 *
 *   bt_uart_setup -s uart <baud> <tty>
 *
 * The arguments are bt_test's, which Sonix Player's bluetooth.c runs it with
 * on an AIC8800 R1. It does what the stock "bt_test -s uart" does, and
 * nothing more: open the tty, flush it,
 * set it to <baud> 8N1, raw, RTS/CTS on, and exit 0. The settings stay with
 * the tty after the close. The stock binary sends nothing to the chip here.
 * AIC's newer source (aicrf_test/bt_test.c) sends an HCI reset and then
 * stays up as a TCP server on port 5001. That would hang the callers, which
 * wait for it to exit.
 *
 * AIC's RF test commands (-c, -w, -H, -s usb, -s wlan) are not here.
 *
 * Copyright (c) 2026 Sonix Player contributors. MIT licence.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static const struct {
	long rate;
	speed_t speed;
} speeds[] = {
	{9600, B9600},	   {19200, B19200},		{38400, B38400},	 {57600, B57600},
	{115200, B115200}, {230400, B230400},	{460800, B460800},	 {500000, B500000},
	{576000, B576000}, {921600, B921600},	{1000000, B1000000}, {1152000, B1152000},
	{1500000, B1500000}, {2000000, B2000000}, {2500000, B2500000}, {3000000, B3000000},
};

static void usage(void) {
	fprintf(stderr, "usage: bt_uart_setup -s uart <baud> <tty>\n"
					"  sets <tty> to <baud> 8N1, raw, with RTS/CTS, and exits\n");
}

static int uart_setup(const char *tty, long rate, speed_t speed) {
	int fd = open(tty, O_RDWR | O_NOCTTY | O_NONBLOCK);
	if (fd < 0) {
		fprintf(stderr, "bt_uart_setup: %s: %s\n", tty, strerror(errno));
		return 1;
	}
	tcflush(fd, TCIOFLUSH);
	int flags = fcntl(fd, F_GETFL);
	if (flags >= 0) {
		fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
	}

	struct termios t;
	if (tcgetattr(fd, &t) != 0) {
		fprintf(stderr, "bt_uart_setup: %s: tcgetattr: %s\n", tty, strerror(errno));
		close(fd);
		return 1;
	}
	cfsetospeed(&t, speed);
	cfsetispeed(&t, speed);
	t.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB);
	t.c_cflag |= CS8 | CLOCAL | CREAD | CRTSCTS;
	t.c_iflag = IGNBRK;
	t.c_oflag = 0;
	t.c_lflag = 0;
	if (tcsetattr(fd, TCSANOW, &t) != 0) {
		fprintf(stderr, "bt_uart_setup: %s: tcsetattr: %s\n", tty, strerror(errno));
		close(fd);
		return 1;
	}
	close(fd);
	printf("bt_uart_setup: %s at %ld baud, 8N1, RTS/CTS\n", tty, rate);
	return 0;
}

int main(int argc, char **argv) {
	if (argc != 5 || strcmp(argv[1], "-s") != 0 || strcmp(argv[2], "uart") != 0) {
		usage();
		return 2;
	}

	char *end;
	long rate = strtol(argv[3], &end, 10);
	if (end == argv[3] || *end) {
		usage();
		return 2;
	}
	for (size_t i = 0; i < sizeof(speeds) / sizeof(speeds[0]); i++) {
		if (speeds[i].rate == rate) {
			return uart_setup(argv[4], rate, speeds[i].speed);
		}
	}
	fprintf(stderr, "bt_uart_setup: %ld baud is not supported\n", rate);
	return 2;
}
