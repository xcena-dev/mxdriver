/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MX_DMA_PORT_INTERLEAVE_H
#define _MX_DMA_PORT_INTERLEAVE_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/types.h>
#else
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
typedef uint64_t u64;
#endif

#define MX_V2_CQ_CONTROL(status)	(((status) >> 6) & 0xf)
#define MX_V2_CQ_CONTROL_DMA_SUCCESS	1
#define MX_V2_CQ_CONTROL_COMMAND_ERROR	2

static inline bool mx_v2_cq_failed(unsigned int status)
{
	unsigned int control = MX_V2_CQ_CONTROL(status);

	/* INTENTIONAL: firmware without the CQ control field reports 0 on every completion. */
	return control != 0 && control != MX_V2_CQ_CONTROL_DMA_SUCCESS;
}

enum {
	MX_PORT_INTERLEAVE_REJECTED = 0,
	MX_PORT_INTERLEAVE_SUCCESS = 1,
	MX_PORT_INTERLEAVE_MISMATCH = 2,
	MX_PORT_INTERLEAVE_RESULT_NONE = -1,
	MX_PORT_INTERLEAVE_RESULT_ERROR = -2,
	MX_PORT_INTERLEAVE_RESULT_UNSUPPORTED = -3,
	MX_PORT_INTERLEAVE_RESULT_INVALID = -4,
	MX_PORT_INTERLEAVE_RESULT_BUSY = -5,
	MX_PORT_INTERLEAVE_RESULT_TIMEOUT = -6,
};

static inline int mx_port_interleave_answer(unsigned int control, u64 payload,
					    int *answer)
{
	if (control == MX_V2_CQ_CONTROL_COMMAND_ERROR) {
		*answer = MX_PORT_INTERLEAVE_RESULT_UNSUPPORTED;
		return -EOPNOTSUPP;
	}
	if (control != MX_V2_CQ_CONTROL_DMA_SUCCESS ||
	    payload > MX_PORT_INTERLEAVE_MISMATCH) {
		*answer = MX_PORT_INTERLEAVE_RESULT_INVALID;
		return -EPROTO;
	}
	*answer = (int)payload;
	if (payload == MX_PORT_INTERLEAVE_SUCCESS)
		return 0;
	return payload == MX_PORT_INTERLEAVE_MISMATCH ? -EXDEV : -EREMOTEIO;
}

static inline int mx_port_interleave_unanswered(int err)
{
	if (err == -EBUSY)
		return MX_PORT_INTERLEAVE_RESULT_BUSY;
	if (err == -ETIMEDOUT)
		return MX_PORT_INTERLEAVE_RESULT_TIMEOUT;
	return MX_PORT_INTERLEAVE_RESULT_ERROR;
}

#endif
