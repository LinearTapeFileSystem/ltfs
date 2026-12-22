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
#include <stdio.h>
#include <stdlib.h>

#include "libltfs/ltfs.h"
#include "libltfs/ltfs_fsops.h"
#include "libltfs/ltfs_fsops_raw.h"
#include "libltfs/fs.h"
#include "libltfs/iosched.h"
#include "libltfs/plugin.h"
#include "libltfs/tape.h"

#define BLOCK_SIZE 4096
#define DATA_SIZE  1000

struct fake_tape {
	int error;
	int writes;
};

static int failures = 0;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: check failed: %s\n", __func__, __LINE__, #cond); \
			++failures; \
		} \
	} while (0)

static int fake_write(void *device, const char *buf, size_t count, struct tc_position *pos)
{
	struct fake_tape *tape = device;
	int error = tape->error;

	(void)buf;
	++tape->writes;
	tape->error = 0;
	if (error == -LTFS_NO_SPACE)
		pos->early_warning = true;
	else if (error)
		return error;
	++pos->block;
	return (int)count;
}

static int fake_locate(void *device, struct tc_position dest, struct tc_position *pos)
{
	(void)device;
	pos->partition = dest.partition;
	pos->block = dest.block;
	return 0;
}

static bool fake_is_readonly(void *device)
{
	(void)device;
	return false;
}

static struct tape_ops fake_ops = {
	.write       = fake_write,
	.locate      = fake_locate,
	.is_readonly = fake_is_readonly,
};

static struct ltfs_volume *open_volume(struct fake_tape *tape, struct libltfs_plugin *scheduler)
{
	struct ltfs_volume *vol = NULL;

	if (ltfs_volume_alloc("write_error_test", &vol) < 0)
		exit(EXIT_FAILURE);
	vol->label->blocksize = BLOCK_SIZE;
	vol->label->partid_ip = vol->label->part_num2id[0] = 'a';
	vol->label->partid_dp = vol->label->part_num2id[1] = 'b';
	vol->ip_index_file_end = true;
	vol->device->backend = &fake_ops;
	vol->device->backend_data = tape;
	vol->device->max_block_size = BLOCK_SIZE;
	ltfs_set_scheduler_cache(1, 1, vol);
	if (iosched_init(scheduler, vol) < 0)
		exit(EXIT_FAILURE);
	return vol;
}

static void close_volume(struct ltfs_volume *vol)
{
	iosched_destroy(vol);
	vol->device->backend_data = NULL;
	ltfs_volume_free(&vol);
}

static struct dentry *open_file(struct ltfs_volume *vol)
{
	struct dentry *d = fs_allocate_dentry(NULL, "file", NULL, false, false, false, vol->index);

	if (!d)
		exit(EXIT_FAILURE);
	d->vol = vol;
	ltfs_fsraw_get_dentry(d, vol);
	return d;
}

static void write_file(struct dentry *d, struct ltfs_volume *vol)
{
	static const char data[DATA_SIZE];

	CHECK(ltfs_fsops_write(d, data, DATA_SIZE, 0, true, vol) == 0);
}

static void test_no_error(struct libltfs_plugin *scheduler)
{
	struct fake_tape tape = { .error = 0 };
	struct ltfs_volume *vol = open_volume(&tape, scheduler);
	struct dentry *d = open_file(vol);

	write_file(d, vol);
	CHECK(tape.writes == 0);
	CHECK(ltfs_fsops_flush(NULL, false, vol) == 0);
	CHECK(tape.writes == 1);
	CHECK(ltfs_fsops_flush(d, false, vol) == 0);
	CHECK(ltfs_fsops_close(d, true, false, true, vol) == 0);

	fs_release_dentry(d);
	close_volume(vol);
}

static void test_next_write(struct libltfs_plugin *scheduler, int error)
{
	static const char data[DATA_SIZE];
	struct fake_tape tape = { .error = error };
	struct ltfs_volume *vol = open_volume(&tape, scheduler);
	struct dentry *d = open_file(vol);

	write_file(d, vol);
	CHECK(ltfs_fsops_flush(NULL, false, vol) == error);
	CHECK(ltfs_fsops_write(d, data, DATA_SIZE, 0, true, vol) == error);
	CHECK(ltfs_fsops_close(d, true, false, true, vol) == 0);
	CHECK(tape.writes == 1);

	fs_release_dentry(d);
	close_volume(vol);
}

static void test_flush_of_all_files(struct libltfs_plugin *scheduler, int error)
{
	struct fake_tape tape = { .error = error };
	struct ltfs_volume *vol = open_volume(&tape, scheduler);
	struct dentry *d = open_file(vol);

	write_file(d, vol);
	CHECK(ltfs_fsops_flush(NULL, false, vol) == error);
	CHECK(ltfs_fsops_flush(NULL, false, vol) == 0);
	CHECK(ltfs_fsops_flush(d, false, vol) == error);
	CHECK(ltfs_fsops_flush(d, false, vol) == 0);
	CHECK(ltfs_fsops_close(d, true, false, true, vol) == 0);
	CHECK(tape.writes == 1);

	fs_release_dentry(d);
	close_volume(vol);
}

static void test_close_of_another_handle(struct libltfs_plugin *scheduler, int error)
{
	struct fake_tape tape = { .error = error };
	struct ltfs_volume *vol = open_volume(&tape, scheduler);
	struct dentry *d = open_file(vol);

	write_file(d, vol);
	CHECK(ltfs_fsops_flush(NULL, false, vol) == error);
	ltfs_fsraw_get_dentry(d, vol);
	CHECK(ltfs_fsops_close(d, false, false, true, vol) == 0);
	CHECK(ltfs_fsops_flush(d, false, vol) == error);
	CHECK(ltfs_fsops_close(d, true, false, true, vol) == 0);

	fs_release_dentry(d);
	close_volume(vol);
}

int main(int argc, char **argv)
{
	struct libltfs_plugin scheduler = { 0 };
	void *(*get_ops)(void);

	if (argc != 2 || ltfs_init(LTFS_NONE, false, false) < 0 || ltfs_fs_init() < 0)
		return EXIT_FAILURE;
	scheduler.lib_handle = dlopen(argv[1], RTLD_NOW);
	if (! scheduler.lib_handle) {
		printf("%s\n", dlerror());
		return EXIT_FAILURE;
	}
	*(void **)&get_ops = dlsym(scheduler.lib_handle, "iosched_get_ops");
	if (! get_ops)
		return EXIT_FAILURE;
	scheduler.ops = get_ops();

	test_no_error(&scheduler);
	test_next_write(&scheduler, -EDEV_HARDWARE_ERROR);
	test_next_write(&scheduler, -LTFS_NO_SPACE);
	test_flush_of_all_files(&scheduler, -EDEV_HARDWARE_ERROR);
	test_flush_of_all_files(&scheduler, -LTFS_NO_SPACE);
	test_close_of_another_handle(&scheduler, -EDEV_HARDWARE_ERROR);
	test_close_of_another_handle(&scheduler, -LTFS_NO_SPACE);

	ltfs_finish();
	printf("%d failed checks\n", failures);
	return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
