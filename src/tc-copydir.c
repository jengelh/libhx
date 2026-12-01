// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libHX/init.h>
#include <libHX/io.h>

int main(int argc, char **argv)
{
	if (HX_init() <= 0)
		return EXIT_FAILURE;
	if (argc != 3) {
		fprintf(stderr, "Usage: iocp SRCNAME DSTNAME\n");
		return EXIT_FAILURE;
	}
	int ret = HX_copy_dir(argv[1], argv[2], 0);
	if (ret > 0) {
		fprintf(stderr, "Success\n");
		ret = EXIT_SUCCESS;
	} else if (ret == 0) {
		fprintf(stderr, "Unsuccessful (unspecified reason)\n");
		ret = EXIT_FAILURE;
	} else if (ret < 0) {
		fprintf(stderr, "Failure. %s.\n", strerror(-ret));
		ret = EXIT_FAILURE;
	}
	HX_exit();
	return ret;
}
