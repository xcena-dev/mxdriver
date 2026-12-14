#include <assert.h>
#include <stdio.h>

#include "compute_port.h"

static struct mx_compute_state state(enum mx_compute_role role, bool held)
{
	struct mx_compute_state s = { role, 0x1234, held };
	return s;
}

static void decode(void)
{
	struct mx_compute_state s = state(MX_COMPUTE_UNKNOWN, true);

	assert(mx_compute_decode(0xabcdef000100ULL, &s) == 0);
	assert(s.role == MX_COMPUTE_UNPAIRED && s.token == 0xabcdef00ULL && !s.mmap_held);
	assert(mx_compute_decode(0x50001ULL, &s) == 0);
	assert(s.role == MX_COMPUTE_PRIMARY && s.token == 5);
	assert(mx_compute_decode(0x70102ULL, &s) == 0);
	assert(s.role == MX_COMPUTE_SECONDARY && s.token == 7);
	assert(mx_compute_decode(0x70003ULL, &s) == -EPROTO);
	assert(mx_compute_decode(1, &s) == -EPROTO);
	assert(s.role == MX_COMPUTE_SECONDARY && s.token == 7);
}

static void query_status(void)
{
	struct mx_compute_state s = state(MX_COMPUTE_PRIMARY, false);

	assert(mx_compute_query_status(0, false, &s) == 0);
	assert(s.role == MX_COMPUTE_PRIMARY);
	assert(mx_compute_query_status(-EOPNOTSUPP, false, &s) == 0);
	assert(s.role == MX_COMPUTE_UNKNOWN && s.token == 0 && !s.mmap_held);
	s = state(MX_COMPUTE_UNPAIRED, false);
	assert(mx_compute_query_status(-EBUSY, false, &s) == 0);
	assert(s.role == MX_COMPUTE_UNKNOWN && s.mmap_held);
	assert(mx_compute_query_status(-ETIMEDOUT, true, &s) == -ETIMEDOUT);
}

static void mmap_gate(void)
{
	struct mx_compute_state s = state(MX_COMPUTE_UNPAIRED, false);

	assert(mx_compute_mmap_allowed(&s));
	s.role = MX_COMPUTE_PRIMARY;
	assert(mx_compute_mmap_allowed(&s));
	s.role = MX_COMPUTE_UNKNOWN;
	assert(mx_compute_mmap_allowed(&s));
	s.role = MX_COMPUTE_SECONDARY;
	assert(!mx_compute_mmap_allowed(&s));
	s = state(MX_COMPUTE_UNPAIRED, true);
	assert(!mx_compute_mmap_allowed(&s));
}

static void pair_check(void)
{
	struct mx_compute_state s = state(MX_COMPUTE_UNPAIRED, false);

	assert(mx_compute_pair_check(&s, 1, false) == 0);
	assert(mx_compute_pair_check(&s, 1, true) == -EBUSY);
	assert(mx_compute_pair_check(&s, 0, false) == -ENODEV);
	assert(mx_compute_pair_check(&s, 2, false) == -ENODEV);
	s.role = MX_COMPUTE_UNKNOWN;
	assert(mx_compute_pair_check(&s, 1, false) == -EOPNOTSUPP);
}

static void control_status(void)
{
	assert(mx_compute_control_status(MX_V2_CQ_CONTROL_DMA_SUCCESS) == 0);
	assert(mx_compute_control_status(MX_V2_CQ_CONTROL_COMMAND_ERROR) == -EOPNOTSUPP);
	assert(mx_compute_control_status(0) == -EPROTO);
	assert(mx_compute_control_status(0xf) == -EPROTO);
}

static void set_effect(void)
{
	assert(mx_compute_set_effect(-ETIMEDOUT, 0) == MX_SET_AWAITING_COMPLETION);
	assert(mx_compute_set_effect(-EPROTO, 0) == MX_SET_INVALID_COMPLETION);
	assert(mx_compute_set_effect(0, 2) == MX_SET_INVALID_COMPLETION);
	assert(mx_compute_set_effect(0, 1) == MX_SET_APPLIED);
	assert(mx_compute_set_effect(0, 0) == MX_SET_NO_CHANGE);
	assert(mx_compute_set_effect(-EOPNOTSUPP, 0) == MX_SET_NO_CHANGE);
}

#define UNPAIRED_T 0x12340000ULL
#define PRIMARY_T (0x12340000ULL | MX_COMPUTE_PRIMARY)
#define SECONDARY_T (0x12340000ULL | MX_COMPUTE_SECONDARY)

static void settled(void)
{
	struct mx_compute_state s = state(MX_COMPUTE_PRIMARY, false);
	unsigned long long result = 9;
	int ret = 9;

	assert(mx_compute_settled(&s, &ret, &result) && ret == 0 && result == 1);
	s.role = MX_COMPUTE_SECONDARY;
	assert(mx_compute_settled(&s, &ret, &result) && ret == 0 && result == 0);
	s.mmap_held = true;
	assert(mx_compute_settled(&s, &ret, &result) && ret == -EAGAIN);
	s = state(MX_COMPUTE_UNPAIRED, false);
	assert(!mx_compute_settled(&s, &ret, &result));
	s.role = MX_COMPUTE_UNKNOWN;
	assert(!mx_compute_settled(&s, &ret, &result));
}

static void set_timeout_holds_both_until_the_sender_rebinds(void)
{
	struct mx_compute_state a = state(MX_COMPUTE_UNPAIRED, false);
	struct mx_compute_state b = state(MX_COMPUTE_UNPAIRED, false);
	unsigned long long result = 0;
	bool refresh;
	int ret;

	assert(mx_compute_apply_set(-ETIMEDOUT, 0, &a, &b, &refresh) == -ETIMEDOUT);
	assert(!refresh && a.mmap_held && b.mmap_held);
	assert(!mx_compute_mmap_allowed(&a) && !mx_compute_mmap_allowed(&b));
	assert(mx_compute_settled(&b, &ret, &result) && ret == -EAGAIN);

	assert(mx_compute_refresh_allowed(&b));
	assert(mx_compute_refresh(-EBUSY, 0, &b) == -EBUSY && b.mmap_held);
	assert(mx_compute_settled(&b, &ret, &result) && ret == -EAGAIN);
	assert(mx_compute_refresh_allowed(&b));
	assert(mx_compute_refresh(0, UNPAIRED_T, &b) == 0);
	assert(!b.mmap_held && b.role == MX_COMPUTE_UNPAIRED);
	assert(!mx_compute_settled(&b, &ret, &result));
	assert(mx_compute_pair_check(&b, 1, false) == 0);
}

static void applied_set_with_a_failed_peer_query(void)
{
	struct mx_compute_state a = state(MX_COMPUTE_UNPAIRED, false);
	struct mx_compute_state b = state(MX_COMPUTE_UNPAIRED, false);
	unsigned long long result = 0;
	bool refresh;
	int ret;

	assert(mx_compute_apply_set(0, 1, &a, &b, &refresh) == 0 && refresh);
	assert(mx_compute_refresh(0, PRIMARY_T, &a) == 0);
	assert(mx_compute_refresh(-EBUSY, 0, &b) == -EBUSY);
	assert(a.role == MX_COMPUTE_PRIMARY && mx_compute_mmap_allowed(&a));
	assert(b.mmap_held && !mx_compute_mmap_allowed(&b));

	assert(mx_compute_refresh_allowed(&b));
	assert(mx_compute_refresh(0, SECONDARY_T, &b) == 0);
	assert(mx_compute_settled(&b, &ret, &result) && ret == 0 && result == 0);
	assert(!mx_compute_mmap_allowed(&b));
}

static void applied_set_with_a_failed_sender_query(void)
{
	struct mx_compute_state a = state(MX_COMPUTE_UNPAIRED, false);
	struct mx_compute_state b = state(MX_COMPUTE_UNPAIRED, false);
	unsigned long long result = 0;
	bool refresh;
	int ret;

	assert(mx_compute_apply_set(0, 1, &a, &b, &refresh) == 0 && refresh);
	assert(a.role == MX_COMPUTE_PRIMARY && b.role == MX_COMPUTE_SECONDARY);
	assert(!mx_compute_mmap_allowed(&b));
	assert(mx_compute_refresh(-EBUSY, 0, &a) == -EBUSY);
	assert(a.role == MX_COMPUTE_PRIMARY && a.mmap_held);
	assert(!mx_compute_mmap_allowed(&a));
	assert(mx_compute_settled(&a, &ret, &result) && ret == -EAGAIN);

	assert(mx_compute_refresh_allowed(&a));
	assert(mx_compute_refresh(0, PRIMARY_T, &a) == 0);
	assert(mx_compute_settled(&a, &ret, &result) && ret == 0 && result == 1);
	assert(mx_compute_mmap_allowed(&a));
}

static void apply_set_outcomes(void)
{
	struct mx_compute_state a = state(MX_COMPUTE_UNPAIRED, false);
	struct mx_compute_state b = state(MX_COMPUTE_UNPAIRED, false);
	bool refresh;

	assert(mx_compute_apply_set(0, 0, &a, &b, &refresh) == 0);
	assert(!refresh && !a.mmap_held && !b.mmap_held);
	assert(mx_compute_apply_set(0, 2, &a, &b, &refresh) == -EPROTO && refresh);
	assert(mx_compute_apply_set(-EPROTO, 0, &a, &b, &refresh) == -EPROTO && refresh);
	assert(mx_compute_apply_set(-EOPNOTSUPP, 0, &a, &b, &refresh) == -EOPNOTSUPP);
	assert(!refresh && !a.mmap_held && !b.mmap_held);
	assert(mx_compute_refresh(0, 0x5, &a) == -EPROTO && a.mmap_held);
}

static void cq_failure(void)
{
	unsigned int control;

	assert(!mx_v2_cq_failed(0x0069));
	assert(mx_v2_cq_failed(0x00a9));
	assert(!mx_v2_cq_failed(0));
	for (control = MX_V2_CQ_CONTROL_COMMAND_ERROR; control <= 0xf; control++)
		assert(mx_v2_cq_failed(0x0029 | control << 6));
}

static void peer_query_timeout_does_not_block_a_refresh(void)
{
	struct mx_compute_state a = state(MX_COMPUTE_UNPAIRED, false);
	struct mx_compute_state b = state(MX_COMPUTE_UNPAIRED, false);
	bool refresh;

	assert(mx_compute_apply_set(0, 1, &a, &b, &refresh) == 0 && refresh);
	assert(mx_compute_refresh(0, 0x5, &a) == -EPROTO && a.mmap_held);
	assert(mx_compute_refresh_allowed(&a));
	assert(mx_compute_refresh(0, PRIMARY_T, &a) == 0 && !a.mmap_held);
}

int main(void)
{
	decode();
	query_status();
	mmap_gate();
	pair_check();
	control_status();
	settled();
	set_timeout_holds_both_until_the_sender_rebinds();
	applied_set_with_a_failed_peer_query();
	applied_set_with_a_failed_sender_query();
	apply_set_outcomes();
	cq_failure();
	peer_query_timeout_does_not_block_a_refresh();
	set_effect();
	puts("compute role test: PASS");
	return 0;
}
