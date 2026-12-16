#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
set -eu

dir=$(mktemp -d)
trap 'rm -rf -- "$dir"' EXIT
mkdir "$dir/linux"
# INTENTIONAL: The host VFS replaces only kernel dependencies of lease.c.
for header in file filelock uaccess; do
	touch "$dir/linux/$header.h"
done
cp lease.c "$dir"
cp tests/lease_ioctl_stubs.h "$dir/mx_dma.h"
sed -n '/^struct mx_device_lease {/,/^};/p
	/^struct mx_file_ctx {/,/^};/p' mx_dma.h > "$dir/lease_types.h"
${CC:-cc} -std=gnu11 -Wall -Wextra -Werror -pthread -I"$dir" -I. \
	tests/lease_ioctl_test.c -o "$dir/test"
"$dir/test"
