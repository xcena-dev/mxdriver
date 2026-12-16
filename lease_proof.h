/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MX_DMA_LEASE_PROOF_H
#define _MX_DMA_LEASE_PROOF_H

#include <linux/types.h>

struct mx_lease_proof_ctx {
	struct file *slot_source_file;
	struct file *slot_proof_file;
	struct file *lifetime_source_file;
	struct file *lifetime_proof_file;
	__u64 lifetime_tag;
	__u32 slot;
};

static inline void mx_lease_swap_proofs(struct mx_lease_proof_ctx *bound,
					struct mx_lease_proof_ctx *local)
{
	struct mx_lease_proof_ctx old = *bound;

	*bound = *local;
	*local = old;
}

#endif
