// SPDX-License-Identifier: GPL-2.0
#include <stdio.h>
#include <threads.h>
#include <unistd.h>

#include "lease.c"

enum { STATE_FD, PIPE_FD };
static struct super_block tmpfs = { .s_magic = TMPFS_MAGIC };
static struct super_block pipefs = { .s_magic = PIPEFS_MAGIC };
static struct inode state = { .i_mode = S_IFREG, .i_sb = &tmpfs, .i_ino = 1 };
static struct inode pipe_inode = {
	.i_mode = S_IFIFO, .i_sb = &pipefs, .i_ino = 2,
};

static struct file files[] = {
	[STATE_FD] = { .refs = 1, .f_mode = FMODE_READ | FMODE_WRITE,
		       .f_path.dentry = &state },
	[PIPE_FD] = { .refs = 1, .f_mode = FMODE_WRITE,
		      .f_path.dentry = &pipe_inode },
};

static struct mx_file_ctx *ctx;
static pthread_barrier_t copy_gate, lock_gate;
static thread_local bool pause_copy, fail_copy;
static thread_local bool watch_failure, awaiting_rollback;
static thread_local pthread_barrier_t *turn;

static void rendezvous(pthread_barrier_t *gate)
{
	int ret = pthread_barrier_wait(gate);

	assert(!ret || ret == PTHREAD_BARRIER_SERIAL_THREAD);
}

static void mutex_lock(struct mutex *m)
{
	if (awaiting_rollback && m == &ctx->mx_pdev->lease.lock) {
		assert(pthread_mutex_trylock(&ctx->reply_lock.native) == EBUSY);
		awaiting_rollback = false;
	}
	if (turn && m == &ctx->reply_lock) {
		assert(pthread_mutex_trylock(&m->native) == EBUSY);
		rendezvous(&lock_gate);
		rendezvous(turn);
		turn = NULL;
	}
	assert(!pthread_mutex_lock(&m->native));
}

static size_t copy_to_user(void *dest, const void *src, size_t count)
{
	assert(!turn);
	if (pause_copy) {
		rendezvous(&copy_gate);
		rendezvous(&copy_gate);
	}
	if (fail_copy) {
		awaiting_rollback = watch_failure;
		return count;
	}
	memcpy(dest, src, count);
	return 0;
}

static struct file *fget(int fd)
{
	if (fd != STATE_FD && fd != PIPE_FD)
		return NULL;
	get_file(&files[fd]);
	return &files[fd];
}

#define ABI_HEADER(type) \
	.abi_magic = MX_LEASE_ABI_MAGIC, .abi_version = MX_LEASE_ABI_VERSION, \
	.struct_size = sizeof(struct type)

static struct mx_lease_query query(void)
{
	struct mx_device_lease *lease = &ctx->mx_pdev->lease;
	struct mx_lease_query req = {
		ABI_HEADER(mx_lease_query),
		.expected_device_incarnation = lease->device_incarnation,
	};

	assert(!mx_lease_ioctl(ctx, MX_IOCTL_QUERY_LEASE, (unsigned long)&req));
	return req;
}

enum operation { ACQUIRE, BIND, UNBIND };

static long submit(enum operation op)
{
	struct mx_device_lease *lease = &ctx->mx_pdev->lease;
	struct mx_lease_proofs proof = {
		ABI_HEADER(mx_lease_proofs),
		.operation = op == BIND ? MX_LEASE_PROOF_BIND :
					  MX_LEASE_PROOF_UNBIND,
		.state_identity = { 1 }, .slot_fd = -1,
		.lifetime_fd = op == BIND ? PIPE_FD : -1,
		.expected_device_incarnation = lease->device_incarnation,
		.expected_lease_generation = lease->generation,
	};
	struct mx_lease_acquire acquire = {
		ABI_HEADER(mx_lease_acquire),
		.profile = MX_LEASE_PROFILE_STANDALONE_WORKLOAD,
		.state_identity = { 1 }, .state_fd = STATE_FD,
		.expected_device_incarnation = lease->device_incarnation,
		.expected_lease_generation = lease->generation,
	};
	long ret;

	if (op == ACQUIRE)
		return mx_lease_ioctl(ctx, MX_IOCTL_ACQUIRE_LEASE,
				      (unsigned long)&acquire);
	ret = mx_lease_ioctl(ctx, MX_IOCTL_WORKLOAD_PROOFS,
			     (unsigned long)&proof);
	if (!ret)
		assert(!!(proof.grants & MX_LEASE_GRANT_LIFETIME_PROOF_BOUND) ==
		       (op == BIND));
	return ret;
}

static void check_admission(int expected)
{
	int mmap;

	for (mmap = 0; mmap <= 1; mmap++) {
		assert(mx_lease_direct_begin(ctx, mmap) == expected);
		if (!expected)
			mx_lease_direct_end(ctx);
	}
}

struct request {
	enum operation op;
	bool fail;
	bool first;
	pthread_barrier_t release;
	pthread_t thread;
};

static void *run_request(void *arg)
{
	struct request *req = arg;

	pause_copy = req->first;
	fail_copy = req->fail;
	turn = req->first ? NULL : &req->release;
	assert(submit(req->op) == (req->fail ? -EFAULT : 0));
	assert(!turn);
	return NULL;
}

static void run_overlapping(const enum operation *ops, int count,
			    bool last_fails, bool was_bound)
{
	struct request requests[4] = {};
	int i;

	assert(count >= 2 && count <= 4);
	for (i = 0; i < count; i++) {
		struct request *req = &requests[i];

		req->op = ops[i];
		req->first = !i;
		req->fail = i + 1 < count || last_fails;
		assert(!pthread_barrier_init(&req->release, NULL, 2));
		assert(!pthread_create(&req->thread, NULL, run_request, req));
		rendezvous(i ? &lock_gate : &copy_gate);
	}
	if (ops[0] != ACQUIRE) {
		u64 flags = query().grants;

		assert(!!(flags & MX_LEASE_GRANT_LIFETIME_PROOF_BOUND) ==
		       was_bound);
		check_admission(ops[0] == BIND && was_bound ? 0 : -EBUSY);
	}
	for (i = 0; i < count; i++) {
		struct request *req = &requests[i];

		rendezvous(i ? &req->release : &copy_gate);
		assert(!pthread_join(req->thread, NULL));
		assert(!pthread_barrier_destroy(&req->release));
	}
}

static void overlapping_pair(enum operation op, bool last_fails, bool was_bound)
{
	const enum operation ops[] = { op, op };

	run_overlapping(ops, 2, last_fails, was_bound);
}

static void test_acquire(void)
{
	struct mx_lease_query before = query();
	struct mx_lease_query result;

	watch_failure = true;
	fail_copy = true;
	assert(submit(ACQUIRE) == -EFAULT);
	fail_copy = false;
	watch_failure = false;
	assert(!awaiting_rollback);
	result = query();
	assert(result.profile == MX_LEASE_PROFILE_NONE);
	assert(result.family_holder_count == before.family_holder_count);
	assert(result.workload_count == before.workload_count);
	assert(result.grants == before.grants && files[STATE_FD].refs == 1);

	overlapping_pair(ACQUIRE, false, false);
	fail_copy = true;
	assert(submit(ACQUIRE) == -EFAULT);
	fail_copy = false;
	result = query();
	assert(result.profile == MX_LEASE_PROFILE_STANDALONE_WORKLOAD);
	assert(result.family_holder_count == 2 && result.workload_count == 2);
	assert(files[STATE_FD].refs == 1);
}

static void test_proof_replies(void)
{
	const enum operation chain[] = { UNBIND, BIND, UNBIND, BIND };
	u64 initial = query().grants;
	u64 bound = initial | MX_LEASE_GRANT_LIFETIME_PROOF_BOUND;
	int count;

	overlapping_pair(BIND, true, false);
	assert(query().grants == initial);
	assert(files[PIPE_FD].refs == 1);
	check_admission(0);

	overlapping_pair(BIND, false, false);
	assert(query().grants == bound && files[PIPE_FD].refs == 2);
	overlapping_pair(BIND, false, true);
	fail_copy = true;
	assert(submit(BIND) == -EFAULT);
	fail_copy = false;
	assert(query().grants == bound && files[PIPE_FD].refs == 2);

	for (count = 3; count <= 4; count++) {
		run_overlapping(chain, count, true, true);
		assert(query().grants == bound && files[PIPE_FD].refs == 2);
		check_admission(0);
	}
}

static void test_transfer_lifetime(void)
{
	struct mx_transfer transfer = {};

	assert(!mx_lease_direct_begin(ctx, false));
	assert(!mx_lease_transfer_get(ctx, &transfer));
	mx_lease_direct_end(ctx);
	assert(!submit(UNBIND));
	assert(!(query().grants & MX_LEASE_GRANT_LIFETIME_PROOF_BOUND));
	check_admission(-EACCES);
	assert(transfer.lifetime_proof_file == &files[PIPE_FD]);
	assert(files[PIPE_FD].refs == 2 && ctx->refs == 2);
	mx_lease_transfer_put(&transfer);
	assert(files[PIPE_FD].refs == 1 && ctx->refs == 1);
	assert(!transfer.owner_ctx && !transfer.lifetime_proof_file);
}

static void test_empty_unbind(int expected)
{
	struct request req = { .op = UNBIND, .first = true };

	assert(!pthread_create(&req.thread, NULL, run_request, &req));
	rendezvous(&copy_gate);
	check_admission(expected);
	rendezvous(&copy_gate);
	assert(!pthread_join(req.thread, NULL));
}

static void test_cloned_proof(u32 profile)
{
	struct mx_device_lease *lease = &ctx->mx_pdev->lease;
	bool hub = profile == MX_LEASE_PROFILE_HUB_WORKLOAD;
	struct mx_transfer transfer = {};
	struct mx_lease_proofs request = {
		ABI_HEADER(mx_lease_proofs),
		.state_identity = { 1 },
		.expected_device_incarnation = lease->device_incarnation,
		.expected_lease_generation = lease->generation,
		.operation = MX_LEASE_PROOF_BIND,
		.slot_fd = hub ? STATE_FD : -1, .slot = hub ? 1 : 0,
		.lifetime_fd = hub ? -1 : STATE_FD,
		.reserved = { hub ? 0 : MX_LEASE_LIFETIME_OFD_TAG(1) },
	};
	struct mx_lease_proofs unbind = request;
	unsigned long arg = (unsigned long)&request;

	ctx->lease.profile = profile;
	lease->slot_domain_path_valid = hub;
	lease->slot_domain_inode = hub ? &state : NULL;
	files[STATE_FD].f_pos = 1 + (hub ? MX_LEASE_SLOT_MARKER_BASE :
					  MX_LEASE_WORKLOAD_MARKER_BASE);
	fail_copy = true;
	assert(mx_lease_ioctl(ctx, MX_IOCTL_WORKLOAD_PROOFS, arg) == -EFAULT);
	fail_copy = false;
	assert(files[STATE_FD].refs == 1 && !clone_file.refs);
	assert(!mx_lease_ioctl(ctx, MX_IOCTL_WORKLOAD_PROOFS, arg));
	assert(files[STATE_FD].refs == 2 && clone_file.refs == 1);
	assert(!mx_lease_direct_begin(ctx, false));
	assert(!mx_lease_transfer_get(ctx, &transfer));
	mx_lease_direct_end(ctx);
	unbind.operation = MX_LEASE_PROOF_UNBIND;
	unbind.slot_fd = unbind.lifetime_fd = -1;
	arg = (unsigned long)&unbind;
	assert(!mx_lease_ioctl(ctx, MX_IOCTL_WORKLOAD_PROOFS, arg));
	assert((hub ? transfer.slot_proof_file : transfer.lifetime_proof_file)
	       == &clone_file);
	assert(files[STATE_FD].refs == 1 && clone_file.refs == 1);
	mx_lease_transfer_put(&transfer);
	assert(!clone_file.refs);
	ctx->lease.profile = MX_LEASE_PROFILE_STANDALONE_WORKLOAD;
	lease->slot_domain_path_valid = false;
	lease->slot_domain_inode = NULL;
	files[STATE_FD].f_pos = 0;
}

int main(void)
{
	// INTENTIONAL: The fixture starts with an active standalone publisher.
	struct mx_pci_dev dev = {
		.lease = { .state_path_valid = true, .state_inode = &state,
			   .state_identity = { 1 }, .generation = 1,
			   .state_family = MX_LEASE_FAMILY_STANDALONE,
			   .state = { .family = MX_LEASE_FAMILY_STANDALONE,
				      .publishers = 1, .family_holders = 1,
				      .workloads = 1 } },
		.ref.count = 2,
	};

	alarm(15);
	ctx = calloc(1, sizeof(*ctx));
	assert(ctx);
	ctx->mx_pdev = &dev;
	ctx->magic = MAGIC_FILE_CTX;
	ctx->refs = 1;
	mx_lease_init(&dev);
	mutex_init(&dev.compute_sem);
	mutex_init(&ctx->reply_lock);
	assert(!pthread_barrier_init(&copy_gate, NULL, 2));
	assert(!pthread_barrier_init(&lock_gate, NULL, 2));

	test_acquire();
	test_empty_unbind(0);
	test_proof_replies();
	test_transfer_lifetime();
	test_empty_unbind(-EACCES);
	test_cloned_proof(MX_LEASE_PROFILE_HUB_WORKLOAD);
	test_cloned_proof(MX_LEASE_PROFILE_COORDINATOR_WORKLOAD);

	assert(!submit(BIND));
	mx_file_ctx_put(ctx);
	assert(dev.ref.count == 1);
	fput(&files[PIPE_FD]);
	fput(&files[STATE_FD]);
	assert(!files[PIPE_FD].refs && !files[STATE_FD].refs);
	assert(!pthread_barrier_destroy(&copy_gate));
	assert(!pthread_barrier_destroy(&lock_gate));
	mutex_destroy(&dev.compute_sem);
	mutex_destroy(&dev.lease.lock);
	puts("lease ioctl reply and transfer lifetime tests: PASS");
	return 0;
}
