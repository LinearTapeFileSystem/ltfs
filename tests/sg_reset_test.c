/*
**
**  OO_Copyright_BEGIN
**
**
**  Copyright 2010, 2025 IBM Corp. All rights reserved.
**
**  Redistribution and use in source and binary forms, with or without
**   modification, are permitted provided that the following conditions
**  are met:
**  1. Redistributions of source code must retain the above copyright
**     notice, this list of conditions and the following disclaimer.
**  2. Redistributions in binary form must reproduce the above copyright
**     notice, this list of conditions and the following disclaimer in the
**  documentation and/or other materials provided with the distribution.
**  3. Neither the name of the copyright holder nor the names of its
**     contributors may be used to endorse or promote products derived from
**     this software without specific prior written permission.
**
**  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS''
**  AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
**  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
**  ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
**  LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
**  CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
**  SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
**  INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
**  CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
**  ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
**  POSSIBILITY OF SUCH DAMAGE.
**
**
**  OO_Copyright_END
*/

#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "libltfs/ltfs.h"
#include "libltfs/tape.h"
#include "libltfs/ltfs_endian.h"
#include "tape_drivers/vendor_compat.h"
#include "tape_drivers/ibm_tape.h"
#include "tape_drivers/linux/sg/sg_scsi_tape.h"
#include "tape_drivers/linux/sg/sg_tape.h"

#define BLOCK_SIZE  4096
#define START_BLOCK 20
#define EOD_BLOCK   30
#define DID_ERROR   0x07

struct fake_drive {
	uint32_t partition;
	uint64_t block;
	bool     fail_next;
	int      fail_errno;
	bool     fail_rewinds;
	bool     changed;
};

static struct fake_drive drive;
static int failures = 0;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			printf("%s: check failed: %s\n", name, #cond); \
			++failures; \
		} \
	} while (0)

int ioctl(int fd, unsigned long request, ...)
{
	sg_io_hdr_t *req;
	va_list ap;

	(void)fd;
	(void)request;
	va_start(ap, request);
	req = va_arg(ap, sg_io_hdr_t *);
	va_end(ap);

	switch (req->cmdp[0]) {
	case READ:
	case WRITE:
		if (drive.fail_next) {
			drive.fail_next = false;
			if (drive.fail_rewinds)
				drive.partition = drive.block = 0;
			if (drive.fail_errno) {
				errno = drive.fail_errno;
				return -1;
			}
			req->host_status = DID_ERROR;
			return 0;
		}
		if (req->cmdp[0] == READ && drive.block == EOD_BLOCK) {
			req->masked_status = SCSI_CHECK_CONDITION;
			req->sb_len_wr = 18;
			req->sbp[0]  = 0x70;
			req->sbp[2]  = 0x08;
			req->sbp[13] = 0x05;
			return 0;
		}
		if (req->cmdp[0] == READ)
			memset(req->dxferp, (int)drive.block, req->dxfer_len);
		++drive.block;
		break;
	case READ_POSITION:
		memset(req->dxferp, 0, req->dxfer_len);
		ltfs_u32tobe((unsigned char *)req->dxferp + 4, drive.partition);
		ltfs_u64tobe((unsigned char *)req->dxferp + 8, drive.block);
		break;
	case LOAD_UNLOAD:
	case ERASE:
		drive.changed = true;
		break;
	default:
		break;
	}
	return 0;
}

int nanosleep(const struct timespec *req, struct timespec *rem)
{
	(void)req;
	(void)rem;
	return 0;
}

static void test_reset(struct tape_ops *ops, struct sg_data *priv, uint32_t partition, bool write,
	int fail_errno, bool rewinds)
{
	char buf[BLOCK_SIZE] = { 0 }, name[100];
	struct tc_position pos = { .partition = partition, .block = START_BLOCK };
	int ret;

	snprintf(name, sizeof(name), "%s in partition %u, %s, drive %s", write ? "write" : "read", partition,
		fail_errno ? strerror(fail_errno) : "host error", rewinds ? "at the start of partition 0" : "not moved");
	drive = (struct fake_drive){ .partition = partition, .block = START_BLOCK, .fail_next = true,
		.fail_errno = fail_errno, .fail_rewinds = rewinds };

	ret = write ? ops->write(priv, buf, BLOCK_SIZE, &pos) : ops->read(priv, buf, BLOCK_SIZE, &pos, false);
	CHECK(! drive.fail_next);
	if (rewinds) {
		CHECK(partition == 0 ? ret < 0 : ret == -EDEV_POR_OR_BUS_RESET);
		CHECK(pos.block == START_BLOCK);
		CHECK(drive.block == 0);
	} else {
		CHECK(ret == (write ? DEVICE_GOOD : BLOCK_SIZE));
		CHECK(pos.block == START_BLOCK + 1);
		CHECK(drive.block == START_BLOCK + 1);
		CHECK(write || buf[0] == START_BLOCK);
	}
}

static void test_eod_recovery(struct tape_ops *ops, struct sg_data *priv)
{
	const char *name = "EOD recovery";
	struct device_data *dev;

	if (tape_device_alloc(&dev) < 0)
		exit(EXIT_FAILURE);
	dev->backend = ops;
	dev->backend_data = priv;
	dev->position.partition = 1;
	dev->position.block = START_BLOCK;
	drive = (struct fake_drive){ .partition = 1, .block = START_BLOCK, .fail_next = true, .fail_rewinds = true };

	CHECK(tape_recover_eod_status(dev, NULL) == -EDEV_POR_OR_BUS_RESET);
	CHECK(! drive.fail_next);
	CHECK(! drive.changed);

	dev->backend = NULL;
	dev->backend_data = NULL;
	tape_device_free(&dev, NULL, false);
}

int main(int argc, char **argv)
{
	struct sg_data priv = { .use_sili = true, .devname = "fake" };
	struct tape_ops *(*get_ops)(void);
	int (*init_timeout)(struct timeout_tape **, int);
	void *plugin;
	int i;

	if (argc != 2 || ltfs_init(LTFS_NONE, false, false) < 0)
		return EXIT_FAILURE;
	plugin = dlopen(argv[1], RTLD_NOW);
	if (! plugin) {
		printf("%s\n", dlerror());
		return EXIT_FAILURE;
	}
	*(void **)&get_ops = dlsym(plugin, "tape_dev_get_ops");
	*(void **)&init_timeout = dlsym(plugin, "ibm_tape_init_timeout");
	if (! get_ops || ! init_timeout || init_timeout(&priv.timeouts, DRIVE_LTO6) < 0)
		return EXIT_FAILURE;

	for (i = 0; i < 16; ++i)
		test_reset(get_ops(), &priv, i >> 3, i & 1, i & 2 ? ENOMEM : 0, i & 4);
	test_eod_recovery(get_ops(), &priv);

	ltfs_finish();
	printf("%d failed checks\n", failures);
	return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
