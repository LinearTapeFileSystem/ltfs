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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libltfs/ltfs.h"
#include "libltfs/ltfs_fsops_raw.h"
#include "libltfs/fs.h"
#include "libltfs/tape.h"

#define BLOCK_SIZE  4096
#define BLOCKS      6
#define FIRST_BLOCK 10
#define NO_BLOCK    ((tape_block_t)-1)

enum error_position {
	AFTER_BLOCK,
	BEFORE_BLOCK,
};

struct fake_tape {
	tape_block_t block;
	tape_block_t bad_block;
	enum error_position error_position;
	int reads;
	int locates;
};

static int failures = 0;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: check failed: %s\n", __func__, __LINE__, #cond); \
			++failures; \
		} \
	} while (0)

static int fake_read(void *device, char *buf, size_t count, struct tc_position *pos,
	const bool unusual_size)
{
	struct fake_tape *tape = device;

	(void)unusual_size;
	++tape->reads;
	if (tape->block == tape->bad_block) {
		tape->bad_block = NO_BLOCK;
		if (tape->error_position == AFTER_BLOCK)
			++tape->block;
		else
			memset(buf, 0xff, count / 2);
		return -EDEV_READ_PERM;
	}

	memset(buf, (int)(tape->block - FIRST_BLOCK), count);
	++tape->block;
	++pos->block;
	return (int)count;
}

static int fake_locate(void *device, struct tc_position dest, struct tc_position *pos)
{
	struct fake_tape *tape = device;

	++tape->locates;
	tape->block = dest.block;
	*pos = dest;
	return 0;
}

static struct tape_ops fake_ops = {
	.read   = fake_read,
	.locate = fake_locate,
};

static struct ltfs_volume *open_volume(struct fake_tape *tape)
{
	struct ltfs_volume *vol = NULL;

	if (ltfs_volume_alloc("read_error_test", &vol) < 0)
		exit(EXIT_FAILURE);
	vol->label->blocksize = BLOCK_SIZE;
	vol->label->partid_ip = vol->label->part_num2id[0] = 'a';
	vol->label->partid_dp = vol->label->part_num2id[1] = 'b';
	vol->device->backend = &fake_ops;
	vol->device->backend_data = tape;
	return vol;
}

static void close_volume(struct ltfs_volume *vol)
{
	vol->device->backend_data = NULL;
	ltfs_volume_free(&vol);
}

static struct dentry *add_file(struct ltfs_volume *vol)
{
	struct dentry *d = fs_allocate_dentry(NULL, "file", NULL, false, false, false, vol->index);
	struct extent_info *extent = calloc(1, sizeof(*extent));

	if (!d || !extent)
		exit(EXIT_FAILURE);
	extent->start.partition = 'b';
	extent->start.block = FIRST_BLOCK;
	extent->bytecount = (uint64_t)BLOCKS * BLOCK_SIZE;
	TAILQ_INSERT_TAIL(&d->extentlist, extent, list);
	d->size = d->realsize = extent->bytecount;
	return d;
}

static int read_block(struct dentry *d, int block, struct ltfs_volume *vol)
{
	unsigned char buf[BLOCK_SIZE];
	ssize_t ret = ltfs_fsraw_read(d, (char *)buf, BLOCK_SIZE, (off_t)block * BLOCK_SIZE, vol);

	if (ret < 0)
		return (int)ret;
	if (ret != BLOCK_SIZE || memcmp(buf, buf + 1, BLOCK_SIZE - 1) != 0)
		return -1;
	return buf[0];
}

static void test_no_error(void)
{
	struct fake_tape tape = { .bad_block = NO_BLOCK };
	struct ltfs_volume *vol = open_volume(&tape);
	struct dentry *d = add_file(vol);
	int i;

	for (i = 0; i < BLOCKS; ++i)
		CHECK(read_block(d, i, vol) == i);
	CHECK(tape.reads == BLOCKS);
	CHECK(tape.locates == 1);

	fs_release_dentry(d);
	close_volume(vol);
}

static void test_error(enum error_position error_position)
{
	struct fake_tape tape = { .bad_block = FIRST_BLOCK + 2, .error_position = error_position };
	struct ltfs_volume *vol = open_volume(&tape);
	struct dentry *d = add_file(vol);
	int i;

	for (i = 0; i < BLOCKS; ++i)
		CHECK(read_block(d, i, vol) == (i == 2 ? -EDEV_READ_PERM : i));
	CHECK(read_block(d, 2, vol) == 2);

	fs_release_dentry(d);
	close_volume(vol);
}

static void test_retry(enum error_position error_position)
{
	struct fake_tape tape = { .bad_block = FIRST_BLOCK + 2, .error_position = error_position };
	struct ltfs_volume *vol = open_volume(&tape);
	struct dentry *d = add_file(vol);
	int i;

	CHECK(read_block(d, 1, vol) == 1);
	CHECK(read_block(d, 2, vol) == -EDEV_READ_PERM);
	for (i = 2; i < BLOCKS; ++i)
		CHECK(read_block(d, i, vol) == i);

	fs_release_dentry(d);
	close_volume(vol);
}

static void test_previous_block(enum error_position error_position)
{
	struct fake_tape tape = { .bad_block = FIRST_BLOCK + 2, .error_position = error_position };
	struct ltfs_volume *vol = open_volume(&tape);
	struct dentry *d = add_file(vol);

	CHECK(read_block(d, 1, vol) == 1);
	CHECK(read_block(d, 2, vol) == -EDEV_READ_PERM);
	CHECK(read_block(d, 1, vol) == 1);

	fs_release_dentry(d);
	close_volume(vol);
}

static void test_previous_block_after_seek(enum error_position error_position)
{
	struct fake_tape tape = { .bad_block = FIRST_BLOCK + 4, .error_position = error_position };
	struct tc_position after_block = { .partition = 1, .block = FIRST_BLOCK + 2 };
	struct ltfs_volume *vol = open_volume(&tape);
	struct dentry *d = add_file(vol);

	CHECK(read_block(d, 1, vol) == 1);
	CHECK(read_block(d, 4, vol) == -EDEV_READ_PERM);
	CHECK(tape_seek(vol->device, &after_block) == 0);
	CHECK(read_block(d, 1, vol) == 1);

	fs_release_dentry(d);
	close_volume(vol);
}

int main(void)
{
	if (ltfs_init(LTFS_NONE, false, false) < 0 || ltfs_fs_init() < 0)
		return EXIT_FAILURE;

	test_no_error();
	test_error(AFTER_BLOCK);
	test_error(BEFORE_BLOCK);
	test_retry(AFTER_BLOCK);
	test_retry(BEFORE_BLOCK);
	test_previous_block(AFTER_BLOCK);
	test_previous_block(BEFORE_BLOCK);
	test_previous_block_after_seek(AFTER_BLOCK);
	test_previous_block_after_seek(BEFORE_BLOCK);

	ltfs_finish();
	printf("%d failed checks\n", failures);
	return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
