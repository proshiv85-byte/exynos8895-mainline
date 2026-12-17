// SPDX-License-Identifier: GPL-2.0
/*
 * Give hci0 its public address from EFS: the BCM4347B0 comes up with the
 * chip's default address, so the kernel keeps it "unconfigured" and
 * Android's Bluetooth HAL never sees it. Same as btmgmt public-addr
 * (MGMT Set Public Address), which Android doesn't have.
 *
 *   bt-addr [file]    (default /efs/bluetooth/bt_addr, "xx:xx:xx:xx:xx:xx")
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define BTPROTO_HCI		1
#define HCI_CHANNEL_CONTROL	3
#define HCI_DEV_NONE		0xffff
#define MGMT_OP_SET_PUBLIC_ADDRESS 0x0039
#define MGMT_EV_CMD_COMPLETE	0x0001
#define MGMT_EV_CMD_STATUS	0x0002

struct sockaddr_hci {
	sa_family_t hci_family;
	unsigned short hci_dev;
	unsigned short hci_channel;
};

static int set_addr(const char *path)
{
	unsigned int a[6];
	uint8_t pkt[6 + 6], rsp[64];
	struct sockaddr_hci sa = { AF_BLUETOOTH, HCI_DEV_NONE, HCI_CHANNEL_CONTROL };
	FILE *f = fopen(path, "r");
	int fd, i, n;

	if (!f || fscanf(f, "%x:%x:%x:%x:%x:%x", &a[0], &a[1], &a[2], &a[3],
			 &a[4], &a[5]) != 6) {
		fprintf(stderr, "bt-addr: no address in %s\n", path);
		return 1;
	}
	fclose(f);

	/* opcode, controller index 0, parameter length; address LSB first */
	pkt[0] = MGMT_OP_SET_PUBLIC_ADDRESS & 0xff;
	pkt[1] = MGMT_OP_SET_PUBLIC_ADDRESS >> 8;
	pkt[2] = 0;
	pkt[3] = 0;
	pkt[4] = 6;
	pkt[5] = 0;
	for (i = 0; i < 6; i++)
		pkt[6 + i] = a[5 - i];

	fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
	if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		perror("bt-addr: mgmt socket");
		return 1;
	}
	if (write(fd, pkt, sizeof(pkt)) != sizeof(pkt)) {
		perror("bt-addr: write");
		return 1;
	}
	/* first reply for our opcode: status is the byte after the opcode */
	for (;;) {
		n = read(fd, rsp, sizeof(rsp));
		if (n < 9)
			break;
		if ((rsp[0] == MGMT_EV_CMD_COMPLETE || rsp[0] == MGMT_EV_CMD_STATUS) &&
		    rsp[6] == (MGMT_OP_SET_PUBLIC_ADDRESS & 0xff) &&
		    rsp[7] == MGMT_OP_SET_PUBLIC_ADDRESS >> 8) {
			if (rsp[8])
				fprintf(stderr, "bt-addr: status %#x\n", rsp[8]);
			close(fd);
			return rsp[8] ? 1 : 0;
		}
	}
	fprintf(stderr, "bt-addr: no reply\n");
	return 1;
}

int main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : "/efs/bluetooth/bt_addr";
	struct timespec t = { 0, 500 * 1000 * 1000 };
	int i;

	/* hci0 appears once hci_bcm has downloaded its patch: retry for 15 s */
	for (i = 0; i < 30; i++) {
		if (!set_addr(path))
			return 0;
		nanosleep(&t, NULL);
	}
	return 1;
}
