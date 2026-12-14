/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MX_DMA_COMPUTE_PORT_H
#define _MX_DMA_COMPUTE_PORT_H

#include "port_interleave.h"

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <stdbool.h>
#endif

enum mx_compute_role {
	MX_COMPUTE_UNPAIRED,
	MX_COMPUTE_PRIMARY,
	MX_COMPUTE_SECONDARY,
	MX_COMPUTE_UNKNOWN,
};

struct mx_compute_state {
	enum mx_compute_role role;
	unsigned long long token;
	bool mmap_held;
};

static inline int mx_compute_decode(unsigned long long result,
				    struct mx_compute_state *state)
{
	unsigned long long role = result & 0xff;
	unsigned long long token = result >> 16;

	if (role > MX_COMPUTE_SECONDARY || token == 0)
		return -EPROTO;
	state->role = (enum mx_compute_role)role;
	state->token = token;
	state->mmap_held = false;
	return 0;
}

static inline int mx_compute_query_status(int ret, bool poisoned,
					  struct mx_compute_state *state)
{
	if (!ret)
		return 0;
	if (poisoned && ret != -EOPNOTSUPP)
		return ret;
	state->role = MX_COMPUTE_UNKNOWN;
	state->token = 0;
	state->mmap_held = ret != -EOPNOTSUPP;
	return 0;
}

static inline int mx_compute_refresh(int ret, unsigned long long result,
				     struct mx_compute_state *state)
{
	struct mx_compute_state next = *state;

	if (!ret)
		ret = mx_compute_decode(result, &next);
	if (!ret)
		*state = next;
	else
		state->mmap_held = true;
	return ret;
}

static inline bool mx_compute_mmap_allowed(const struct mx_compute_state *state)
{
	return state->role != MX_COMPUTE_SECONDARY && !state->mmap_held;
}

static inline int mx_compute_pair_check(const struct mx_compute_state *self,
					int peers, bool busy)
{
	if (self->role != MX_COMPUTE_UNPAIRED)
		return -EOPNOTSUPP;
	if (peers != 1)
		return -ENODEV;
	return busy ? -EBUSY : 0;
}

static inline int mx_compute_control_status(unsigned int control)
{
	if (control == MX_V2_CQ_CONTROL_COMMAND_ERROR)
		return -EOPNOTSUPP;
	return control == MX_V2_CQ_CONTROL_DMA_SUCCESS ? 0 : -EPROTO;
}

static inline bool mx_compute_refresh_allowed(const struct mx_compute_state *self)
{
	return self->mmap_held;
}

static inline bool mx_compute_settled(const struct mx_compute_state *self,
				      int *ret, unsigned long long *result)
{
	if (self->mmap_held) {
		*ret = -EAGAIN;
		return true;
	}
	if (self->role != MX_COMPUTE_PRIMARY && self->role != MX_COMPUTE_SECONDARY)
		return false;
	*result = self->role == MX_COMPUTE_PRIMARY;
	*ret = 0;
	return true;
}

enum mx_compute_set_effect {
	MX_SET_NO_CHANGE,
	MX_SET_APPLIED,
	MX_SET_INVALID_COMPLETION,
	MX_SET_AWAITING_COMPLETION,
};

static inline enum mx_compute_set_effect
mx_compute_set_effect(int ret, unsigned long long result)
{
	if (ret == -ETIMEDOUT)
		return MX_SET_AWAITING_COMPLETION;
	if (ret == -EPROTO || (!ret && result > 1))
		return MX_SET_INVALID_COMPLETION;
	return !ret && result == 1 ? MX_SET_APPLIED : MX_SET_NO_CHANGE;
}

static inline int mx_compute_apply_set(int ret, unsigned long long result,
				       struct mx_compute_state *dev,
				       struct mx_compute_state *peer, bool *refresh)
{
	*refresh = false;
	switch (mx_compute_set_effect(ret, result)) {
	case MX_SET_AWAITING_COMPLETION:
		dev->mmap_held = true;
		peer->mmap_held = true;
		return ret;
	case MX_SET_INVALID_COMPLETION:
		*refresh = true;
		return -EPROTO;
	case MX_SET_APPLIED:
		dev->role = MX_COMPUTE_PRIMARY;
		peer->role = MX_COMPUTE_SECONDARY;
		*refresh = true;
		return 0;
	case MX_SET_NO_CHANGE:
		break;
	}
	return ret;
}

#endif
