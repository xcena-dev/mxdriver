/* SPDX-License-Identifier: GPL-2.0 */
#ifndef MX_LEASE_IOCTL_STUBS_H
#define MX_LEASE_IOCTL_STUBS_H

#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "compute_port.h"
#include "lease_proof.h"
#include "lease_sm.h"

typedef __u16 u16;
#define refcount_t atomic_uint

#define U32_MAX UINT32_MAX
#define OFFSET_MAX INT64_MAX
#define __user
#define READ_ONCE(x) (x)
#define container_of(p, type, member) \
	((typeof(type) *)((char *)(p) - offsetof(type, member)))
#define kfree free
#define ERR_PTR(n) ((void *)(intptr_t)(n))
#define PTR_ERR(p) ((long)(intptr_t)(p))
#define IS_ERR(p) ((uintptr_t)(p) >= (uintptr_t)-4095)

struct mutex {
	pthread_mutex_t native;
};

static void mutex_lock(struct mutex *m);
#define mutex_init(m) assert(!pthread_mutex_init(&(m)->native, NULL))
#define mutex_unlock(m) assert(!pthread_mutex_unlock(&(m)->native))
#define mutex_destroy(m) assert(!pthread_mutex_destroy(&(m)->native))
#define lockdep_assert_held(m) ((void)(m))
#define down_read(m) mutex_lock(m)
#define up_read(m) mutex_unlock(m)
#define atomic_inc(p) ((void)atomic_fetch_add((p), 1))
#define atomic_dec_return_release(p) atomic_fetch_sub((p), 1)
#define refcount_inc(p) atomic_inc(p)
#define refcount_dec_and_test(p) (atomic_fetch_sub((p), 1) == 1)

struct super_block {
	unsigned long s_magic, s_dev;
};

struct inode {
	unsigned long i_ino;
	mode_t i_mode;
	struct super_block *i_sb;
};

struct path {
	void *mnt;
	struct inode *dentry;
};

struct file {
	atomic_int refs;
	unsigned int f_mode;
	loff_t f_pos;
	struct path f_path;
};

#define FMODE_READ 1
#define FMODE_WRITE 2
#define file_inode(f) ((f)->f_path.dentry)
#define new_encode_dev(d) (d)
#define get_file(f) assert(atomic_fetch_add(&(f)->refs, 1) > 0)
#define fput(f) assert(atomic_fetch_sub(&(f)->refs, 1) > 0)
#define path_get(p) ((void)(p))
#define path_put(p) ((void)(p))
#define capable(cap) ((cap) == CAP_SYS_RAWIO)
#define get_random_u64() 17ULL

// INTENTIONAL: test-ofd exercises OFD locks against the real VFS.
struct file_lock {
	struct file *fl_owner, *fl_file;
	int fl_flags, fl_type, fl_pid;
	struct {
		struct file *flc_owner, *flc_file;
		int flc_flags, flc_type, flc_pid;
	} c;
	loff_t fl_start, fl_end;
};

static const struct { int tgid; } host_task = { 1 };
#define current (&host_task)
#define FL_POSIX 1
#define FL_OFDLCK 2
#define FILE_LOCK_DEFERRED 1
static inline void locks_init_lock(struct file_lock *lock)
{
	memset(lock, 0, sizeof(*lock));
}

#define locks_release_private(l) ((void)(l))
static struct file clone_file;

static inline struct file *file_clone_open(struct file *source)
{
	assert(!clone_file.refs);
	clone_file.refs = 1;
	clone_file.f_path = source->f_path;
	clone_file.f_mode = source->f_mode;
	return &clone_file;
}

static inline int vfs_test_lock(struct file *file, struct file_lock *lock)
{
	int conflict = file == &clone_file ? F_WRLCK : F_UNLCK;

	lock->fl_type = conflict;
	lock->c.flc_type = conflict;
	return 0;
}

static inline int vfs_lock_file(struct file *file, int cmd,
				struct file_lock *lock, void *private)
{
	assert(file == &clone_file && cmd == F_SETLK && !private);
	assert(lock->fl_start == lock->fl_end);
	return 0;
}

struct kref { unsigned int count; };

static inline void kref_put(struct kref *ref, void (*release)(struct kref *))
{
	if (!--ref->count)
		release(ref);
}

static inline bool kref_get_unless_zero(struct kref *r)
{
	if (!r->count)
		return false;
	r->count++;
	return true;
}

static inline bool WARN_ON_ONCE(bool condition)
{
	assert(!condition);
	return condition;
}

#define MAGIC_FILE_CTX 0x46494c454354584dUL
#define MX_CDEV_IOCTL 0
#include "lease_types.h"

struct mx_char_dev { int unused; };
struct mx_pci_dev {
	unsigned long magic;
	struct kref ref;
	struct mx_device_lease lease;
	struct mx_compute_state compute;
	// INTENTIONAL: A mutex suffices for these read-side admissions.
	struct mutex compute_sem;
	atomic_uint active_direct;
	struct mx_char_dev mx_cdev[1];
	unsigned int reserved_hio_qid;
	void *bar_map, *io_ref;
};

struct mx_transfer {
	struct mx_file_ctx *owner_ctx;
	struct file *slot_proof_file, *lifetime_proof_file;
};

#define mx_bar_map_put(p) ((void)(p))
#define percpu_ref_exit(p) ((void)(p))
#define copy_from_user(d, s, n) (memcpy(d, s, n), 0)
static size_t copy_to_user(void *dest, const void *src, size_t count);
static struct file *fget(int fd);

#endif
