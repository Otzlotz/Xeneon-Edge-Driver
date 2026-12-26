// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Emulates the two HID devices of a Xeneon Edge through /dev/uhid, so that the
 * driver can be tested without the hardware. Replies follow PROTOCOL.md.
 *
 * SIGUSR1: the user sets the backlight to 77 in the on-screen menu.
 * SIGUSR2: the panel stops answering.
 */
#include <fcntl.h>
#include <linux/uhid.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const unsigned char control_desc[] = {
	0x06, 0x1b, 0xff, 0x09, 0x91, 0xa1, 0x01, 0x85, 0x01,
	0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x3f,
	0x09, 0x01, 0x81, 0x02, 0x09, 0x02, 0x91, 0x02, 0xc0,
};

#define FINGER \
	0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02, 0x09, 0x42, 0x15, 0x00, 0x25, 0x01, \
	0x75, 0x01, 0x95, 0x01, 0x81, 0x02, 0x95, 0x07, 0x81, 0x03, 0x75, 0x08, \
	0x25, 0x0f, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x75, 0x10, \
	0x26, 0x00, 0x0a, 0x09, 0x30, 0x81, 0x02, 0x26, 0xd0, 0x02, 0x09, 0x31, \
	0x81, 0x02, 0xc0

static const unsigned char touch_desc[] = {
	0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01, 0x85, 0x01, FINGER, FINGER,
	0x05, 0x0d, 0x09, 0x54, 0x25, 0x0f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
	0x85, 0x02, 0x09, 0x55, 0x25, 0x0f, 0xb1, 0x02, 0xc0,
};

/* Absolute pointer with the same name, as on the real panel. */
static const unsigned char pointer_desc[] = {
	0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,
	0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01,
	0x95, 0x08, 0x75, 0x01, 0x81, 0x02, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31,
	0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02, 0xc0, 0xc0,
};

static volatile sig_atomic_t osd_change, mute;

static void on_signal(int sig)
{
	if (sig == SIGUSR1)
		osd_change = 1;
	else
		mute = 1;
}

static int create(const char *name, int vendor, int product,
		  const unsigned char *desc, size_t size)
{
	struct uhid_event ev = { .type = UHID_CREATE2 };
	int fd = open("/dev/uhid", O_RDWR | O_CLOEXEC);

	strcpy((char *)ev.u.create2.name, name);
	memcpy(ev.u.create2.rd_data, desc, size);
	ev.u.create2.rd_size = size;
	ev.u.create2.bus = 0x03;
	ev.u.create2.vendor = vendor;
	ev.u.create2.product = product;
	if (fd < 0 || write(fd, &ev, sizeof(ev)) < 0) {
		perror(name);
		_exit(1);
	}
	return fd;
}

static void handle_control(int fd, const struct uhid_event *ev,
			   unsigned char *state)
{
	/* Report items: 0 backlight, 1 contrast, 2 brightness. */
	static const int slot[] = { 1, 2, 0 };
	const unsigned char *d = ev->u.output.data;
	struct uhid_event out = { .type = UHID_INPUT2 };
	unsigned char *r = out.u.input2.data;

	if (mute)
		return;
	r[0] = 0x01;
	r[1] = d[1];
	if (d[1] == 0x0e) {
		memcpy(r + 6, state, 6);
	} else if (d[1] == 0x0f && d[6] == 0x02 && d[7] < 3) {
		printf("SET %02x %02x %d size=%d\n", d[6], d[7], d[8],
		       ev->u.output.size);
		state[slot[d[7]]] = d[8];
		r[2] = 0x0f;
		r[5] = d[6];
		r[6] = d[7];
		r[7] = 0x01;
		r[8] = d[8];
	} else {
		return;
	}
	out.u.input2.size = 64;
	if (write(fd, &out, sizeof(out)) < 0)
		perror("reply");
}

int main(void)
{
	unsigned char state[6] = { 50, 95, 51, 104, 105, 107 };
	struct pollfd p[3];

	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGUSR1, on_signal);
	signal(SIGUSR2, on_signal);
	p[0].fd = create("CORSAIR XENEON EDGE", 0x1b1c, 0x1d0d,
			 control_desc, sizeof(control_desc));
	p[1].fd = create("wch.cn TouchScreen", 0x27c0, 0x0859,
			 touch_desc, sizeof(touch_desc));
	p[2].fd = create("wch.cn TouchScreen", 0x27c0, 0x0859,
			 pointer_desc, sizeof(pointer_desc));

	for (;;) {
		for (int i = 0; i < 3; i++)
			p[i].events = POLLIN;
		int n = poll(p, 3, 100);

		if (osd_change) {
			state[1] = 77;
			osd_change = 0;
		}
		for (int i = 0; n > 0 && i < 3; i++) {
			struct uhid_event ev, reply = { 0 };

			if (!(p[i].revents & POLLIN) ||
			    read(p[i].fd, &ev, sizeof(ev)) < 0)
				continue;
			if (i == 0 && ev.type == UHID_OUTPUT) {
				handle_control(p[i].fd, &ev, state);
			} else if (ev.type == UHID_GET_REPORT) {
				reply.type = UHID_GET_REPORT_REPLY;
				reply.u.get_report_reply.id = ev.u.get_report.id;
				reply.u.get_report_reply.err = 5;
			} else if (ev.type == UHID_SET_REPORT) {
				reply.type = UHID_SET_REPORT_REPLY;
				reply.u.set_report_reply.id = ev.u.set_report.id;
			}
			if (reply.type && write(p[i].fd, &reply, sizeof(reply)) < 0)
				perror("feature reply");
		}
	}
}
