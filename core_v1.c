// SPDX-License-Identifier: <SPDX License Expression>

#include <linux/atomic.h>
#include <linux/sched.h>

#include "mx_dma.h"

enum {
	MXDMA_PAGE_MODE_SINGLE = 0,
	MXDMA_PAGE_MODE_MULTI,
};

#define HMBOX_UPDATE_BITMASK	(1ull << 18)

typedef union {
	struct {
		uint8_t index :7;
		uint8_t phase :1;
	};
	uint8_t full;
} mbox_index_t;

typedef union {
	struct {
		uint64_t mid : 8;
		uint64_t ctx_base : 16;
		uint64_t data_base : 16;
		uint64_t q_size : 4;
		uint64_t data_size : 4;
		uint64_t tail : 8;
		uint64_t head : 8;
	};
	uint64_t u64;
} mbox_context_t;

struct mx_mbox {
	uint64_t r_ctx_addr;
	uint64_t w_ctx_addr;
	uint64_t data_addr;
	mbox_context_t ctx;
	uint32_t depth;
};

static uint32_t get_free_space(struct mx_mbox *mbox)
{
	mbox_index_t head, tail;

	head.full = mbox->ctx.head;
	tail.full = mbox->ctx.tail;

	return head.index - tail.index + mbox->depth * (1 - (head.phase ^ tail.phase));
}

static uint32_t get_pending_count(struct mx_mbox *mbox)
{
	mbox_index_t head, tail;

	head.full = mbox->ctx.head;
	tail.full = mbox->ctx.tail;

	return tail.index - head.index + mbox->depth * (head.phase ^ tail.phase);
}

static uint8_t get_next_index(uint8_t _index, uint32_t count, uint32_t depth)
{
	mbox_index_t last, next;

	last.full = _index;
	next.full = _index;

	next.index = (next.index + count) & (depth - 1);
	if (count && (next.index <= last.index))
		next.phase ^= 1;

	return next.full;
}

static uint32_t get_data_offset(uint8_t _db)
{
	mbox_index_t db;

	db.full = _db;

	return sizeof(uint64_t) * db.index;
}

static void mx_mbox_init(struct mx_mbox *mbox, uint64_t ctx_addr, uint64_t data_addr, uint64_t ctx)
{
	mbox->ctx.u64 = ctx;
	mbox->r_ctx_addr = ctx_addr;
	mbox->w_ctx_addr = ctx_addr | HMBOX_UPDATE_BITMASK;
	mbox->data_addr = data_addr + sizeof(uint64_t) * mbox->ctx.data_base;
	mbox->depth = BIT(mbox->ctx.q_size);
}

struct mx_queue_v1 {
	struct mx_queue common;
	struct mx_mbox sq_mbox;
	struct mx_mbox cq_mbox;
};

struct mx_command {
	union {
		struct {
			uint64_t magic : 16;
			uint64_t opcode : 4;
			uint64_t control : 4;
			uint64_t page_mode : 2;
			uint64_t id : 16;
			uint64_t barrier_index : 6;
			uint64_t subopcode : 6;
			uint64_t rsvd : 10;
		};
		uint64_t header;
	};
	uint64_t size;
	uint64_t device_addr;
	union {
		uint64_t host_addr;
		uint64_t prp_entry1;
		uint64_t doorbell_value;
	};
};

static_assert(sizeof(struct mx_command) <= MX_CMD_INLINE_SIZE,
	      "struct mx_command exceeds MX_CMD_INLINE_SIZE budget in mx_dma.h");

static bool is_pushable(struct mx_queue_v1 *queue)
{
	static const uint32_t data_count = sizeof(struct mx_command) / sizeof(uint64_t);
	struct mx_mbox *mbox = &queue->sq_mbox;

	lockdep_assert_held(&queue->common.sq_lock);

	if (get_free_space(mbox) >= data_count * 2)
		return true;

	mbox->ctx.u64 = readq((void *)mbox->r_ctx_addr);
	return get_free_space(mbox) >= data_count;
}

static bool is_popable(struct mx_queue_v1 *queue)
{
	static const uint32_t data_count = sizeof(struct mx_command) / sizeof(uint64_t);
	struct mx_mbox *mbox = &queue->cq_mbox;
	uint32_t pending_count;

	if (atomic_read(&queue->common.wait_count) <= 0 &&
	    !atomic_read(&queue->common.lv_inflight))
		return false;

	mbox->ctx.u64 = readq((void *)mbox->r_ctx_addr);
	pending_count = get_pending_count(mbox);

	return pending_count >= data_count;
}

static void push_mx_command(struct mx_queue_v1 *queue, struct mx_command *comm)
{
	struct mx_mbox *mbox = &queue->sq_mbox;
	mbox_context_t *ctx = &mbox->ctx;
	void __iomem *data_addr;

	data_addr = (void *)mbox->data_addr + get_data_offset(ctx->tail);
	memcpy_toio(data_addr, comm, sizeof(struct mx_command));

	dev_dbg(queue->common.dev, "SQ+ tail=0x%02x id=0x%04x op=%u ha=0x%llx da=0x%llx len=%llu\n",
			ctx->tail, comm->id, comm->opcode, comm->host_addr, comm->device_addr, comm->size);

	ctx->tail = get_next_index(ctx->tail, sizeof(struct mx_command) / sizeof(uint64_t), mbox->depth);
	writeq(ctx->u64, (void *)mbox->w_ctx_addr);
}

static void pop_mx_command(struct mx_queue_v1 *queue, struct mx_command *comm)
{
	struct mx_mbox *mbox = &queue->cq_mbox;
	mbox_context_t *ctx = &mbox->ctx;
	void __iomem *data_addr;

	data_addr = (void *)mbox->data_addr + get_data_offset(ctx->head);

	comm->header    = readq(data_addr);
	comm->host_addr = readq(data_addr + offsetof(struct mx_command, host_addr));

	dev_dbg(queue->common.dev, "CQ- head=0x%02x id=0x%04x op=%u ha=0x%llx\n",
			ctx->head, comm->id, comm->opcode, comm->host_addr);

	ctx->head = get_next_index(ctx->head, sizeof(struct mx_command) / sizeof(uint64_t), mbox->depth);
	writeq(ctx->u64, (void *)mbox->w_ctx_addr);
}

static bool v1_is_pushable(struct mx_queue *q)
{
	struct mx_queue_v1 *queue = container_of(q, struct mx_queue_v1, common);

	return is_pushable(queue);
}

static void v1_push_command(struct mx_queue *q, void *command)
{
	struct mx_queue_v1 *queue = container_of(q, struct mx_queue_v1, common);

	push_mx_command(queue, (struct mx_command *)command);
}

static bool v1_is_popable(struct mx_queue *q)
{
	struct mx_queue_v1 *queue = container_of(q, struct mx_queue_v1, common);

	return is_popable(queue);
}

static void v1_pop_completion(struct mx_queue *q, struct mx_completion_info *info)
{
	struct mx_queue_v1 *queue = container_of(q, struct mx_queue_v1, common);
	struct mx_command comm;

	pop_mx_command(queue, &comm);
	info->id      = comm.id;
	info->result  = comm.host_addr;
	info->status  = comm.control;
}

static void build_ping_command_v1(void *cmd)
{
	struct mx_command *comm = (struct mx_command *)cmd;

	memset(comm, 0, sizeof(*comm));
	comm->magic = MAGIC_COMMAND;
	comm->id = MX_PING_ID;
	comm->opcode = IO_OPCODE_PING;
}

static const struct mx_queue_ops v1_queue_ops = {
	.is_pushable	= v1_is_pushable,
	.push_command	= v1_push_command,
	.post_submit	= NULL,
	.is_popable	= v1_is_popable,
	.pop_completion	= v1_pop_completion,
	.post_complete	= NULL,
	.build_ping_command = build_ping_command_v1,
};

#define SINGLE_DMA_SIZE		(1 << 10)
#define NUM_OF_DESC_PER_LIST	(SINGLE_DMA_SIZE / sizeof(uint64_t))

static_assert((PAGE_SIZE % SINGLE_DMA_SIZE) == 0,
	      "v1 PRP chunking requires SINGLE_DMA_SIZE to divide PAGE_SIZE");

static struct mx_command *alloc_mx_command(struct mx_transfer *transfer, int opcode)
{
	struct mx_command *comm = (struct mx_command *)transfer->cmd_inline;

	memset(comm, 0, sizeof(*comm));

	comm->magic = MAGIC_COMMAND;
	comm->id = transfer->id;
	comm->opcode = opcode;
	comm->size = transfer->size;
	comm->device_addr = transfer->device_addr;

	return comm;
}

static void *create_mx_command_sg(struct mx_pci_dev *mx_pdev, struct mx_transfer *transfer, int opcode)
{
	struct mx_command *comm;
	struct sg_table *sgt = &transfer->sg_ctx->sgt;
	struct scatterlist *sg = NULL;
	size_t intra_off = 0;
	size_t first_len, desc_cnt;
	int ret;

	comm = alloc_mx_command(transfer, opcode);
	if (!comm) {
		pr_warn("Failed to allocate mx_command for sg transfer\n");
		return ERR_PTR(-ENOMEM);
	}

	ret = mx_sg_locate(sgt, transfer->sg_byte_offset, &sg, &intra_off);
	if (ret) {
		pr_warn("Failed to locate sg slice (id=%u)\n", transfer->id);
		return ERR_PTR(ret);
	}

	first_len = mx_prp_first_chunk_len(sg, intra_off, SINGLE_DMA_SIZE);

	if (transfer->size <= first_len) {
		comm->page_mode = MXDMA_PAGE_MODE_SINGLE;
		comm->host_addr = sg_dma_address(sg) + intra_off;
		if (!comm->host_addr) {
			pr_warn("Failed to get sg_dma_address\n");
			return ERR_PTR(-EINVAL);
		}
		return (void *)comm;
	}

	ret = mx_get_total_desc_count(sg, intra_off, transfer->size, SINGLE_DMA_SIZE, &desc_cnt);
	if (ret) {
		pr_warn("Failed to count descs (err=%d, id=%u)\n", ret, transfer->id);
		return ERR_PTR(ret);
	}

	comm->page_mode = MXDMA_PAGE_MODE_MULTI;
	ret = mx_desc_list_init(mx_pdev, transfer, SINGLE_DMA_SIZE, NUM_OF_DESC_PER_LIST,
				false, desc_cnt, &comm->prp_entry1);
	if (ret) {
		pr_warn("Failed to get desc_list_init (err=%d)\n", ret);
		return ERR_PTR(ret);
	}

	return (void*)comm;
}

static void *create_mx_command_passthru(struct mx_transfer *transfer, int subopcode)
{
	struct mx_command *comm = (struct mx_command *)transfer->cmd_inline;

	memset(comm, 0, sizeof(*comm));

	comm->magic = MAGIC_COMMAND;
	comm->opcode = IO_OPCODE_PASSTHRU;
	comm->id = transfer->id;
	comm->subopcode = subopcode;
	comm->size = transfer->size;
	comm->device_addr = transfer->device_addr;
	comm->host_addr = 0;

	return comm;
}

#define HMBOX_HIO_QID		48
#define HMBOX_RQ_OFFSET		0x1000
#define HIFC_MBOX_BAR_OFFSET	(1ull << 20)

static int init_mx_queue(struct mx_pci_dev* mx_pdev)
{
	struct mx_queue_v1 *queue;
	void __iomem *host_mbox_base, *hifc_mbox_base;
	void __iomem *ctx_addr, *data_addr;
	uint64_t q_offset;
	uint64_t ctx;
	int ret;

	queue = kzalloc(sizeof(struct mx_queue_v1), GFP_KERNEL);
	if (!queue) {
		pr_err("Failed to allocate memory for mx_queue_v1\n");
		return -ENOMEM;
	}

	mx_pdev->page_size = SINGLE_DMA_SIZE;
	mx_pdev->reserved_hio_qid = HMBOX_HIO_QID;

	host_mbox_base = mx_pdev->bar;
	hifc_mbox_base = host_mbox_base + HIFC_MBOX_BAR_OFFSET;
	q_offset = HMBOX_HIO_QID * sizeof(uint64_t);

	ctx_addr = host_mbox_base + q_offset;
	data_addr = hifc_mbox_base;
	ctx = readq(ctx_addr);
	if (ctx == ULLONG_MAX) {
		pr_info("Invalid mbox context (ctx_addr = 0x%p)\n", ctx_addr);
		ret = -EINVAL;
		goto err_free;
	}
	mx_mbox_init(&queue->sq_mbox, (uint64_t)ctx_addr, (uint64_t)data_addr, ctx);

	ctx_addr += HMBOX_RQ_OFFSET;
	data_addr = host_mbox_base;
	ctx = readq(ctx_addr);
	if (ctx == ULLONG_MAX) {
		pr_info("Invalid mbox context (ctx_addr = 0x%p)\n", ctx_addr);
		ret = -EINVAL;
		goto err_free;
	}
	mx_mbox_init(&queue->cq_mbox, (uint64_t)ctx_addr, (uint64_t)data_addr, ctx);

	mx_queue_common_init(&queue->common, mx_pdev, &v1_queue_ops);
	ret = mx_start_io_queue(mx_pdev, &queue->common);
	if (ret)
		goto err_free;

	return 0;

err_free:
	kfree(queue);
	return ret;
}

static int release_mx_queue(struct mx_pci_dev *mx_pdev)
{
	mx_stop_queue_threads(mx_pdev);
	return 0;
}

static void free_mx_queue(struct mx_pci_dev *mx_pdev)
{
	kfree(mx_pdev->io_queue);
	mx_pdev->io_queue = NULL;
}

void register_mx_ops_v1(struct mx_operations *ops)
{
	ops->init_queue =  init_mx_queue;
	ops->release_queue = release_mx_queue;
	ops->free_queue = free_mx_queue;
	ops->create_command_sg = create_mx_command_sg;
	ops->create_command_passthru = create_mx_command_passthru;
}
