// SPDX-License-Identifier: GPL-2.0

#include <assert.h>
#include <stdio.h>

#include "../port_interleave.h"

static void expect_answer(unsigned int cq_status, u64 payload, int err,
			  int answer)
{
	int got = 0x7fff;

	assert(mx_port_interleave_answer(MX_V2_CQ_CONTROL(cq_status), payload,
					 &got) == err);
	assert(got == answer);
}

int main(void)
{
	expect_answer(0x00a9, 0, -EOPNOTSUPP,
		      MX_PORT_INTERLEAVE_RESULT_UNSUPPORTED);
	expect_answer(0x00a8, 1, -EOPNOTSUPP,
		      MX_PORT_INTERLEAVE_RESULT_UNSUPPORTED);

	expect_answer(0x0069, 1, 0, MX_PORT_INTERLEAVE_SUCCESS);
	expect_answer(0x0068, 1, 0, MX_PORT_INTERLEAVE_SUCCESS);
	expect_answer(0x0069, 2, -EXDEV, MX_PORT_INTERLEAVE_MISMATCH);
	expect_answer(0x0069, 0, -EREMOTEIO, MX_PORT_INTERLEAVE_REJECTED);

	expect_answer(0x0069, 3, -EPROTO, MX_PORT_INTERLEAVE_RESULT_INVALID);
	expect_answer(0x0069, 1ULL << 32, -EPROTO,
		      MX_PORT_INTERLEAVE_RESULT_INVALID);
	expect_answer(0x0029, 1, -EPROTO, MX_PORT_INTERLEAVE_RESULT_INVALID);
	expect_answer(0x00e9, 1, -EPROTO, MX_PORT_INTERLEAVE_RESULT_INVALID);
	expect_answer(0x03e9, 1, -EPROTO, MX_PORT_INTERLEAVE_RESULT_INVALID);

	assert(mx_port_interleave_unanswered(-EBUSY) ==
	       MX_PORT_INTERLEAVE_RESULT_BUSY);
	assert(mx_port_interleave_unanswered(-ETIMEDOUT) ==
	       MX_PORT_INTERLEAVE_RESULT_TIMEOUT);
	assert(mx_port_interleave_unanswered(-EIO) ==
	       MX_PORT_INTERLEAVE_RESULT_ERROR);

	printf("port interleave answer: PASS\n");
	return 0;
}
