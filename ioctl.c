// SPDX-License-Identifier: <SPDX License Expression>

#include "mx_dma.h"

#ifndef MX_DMA_DISABLE_TRACE
#include "trace.h"
#else
#define trace_mx_dma_ioctl_enter(dev_id, cmd)				do { } while (0)
#define trace_mx_dma_ioctl_exit(dev_id, cmd, ret)			do { } while (0)
#endif

struct mx_ioctl_data
{
	void *user_addr;
	uint64_t device_addr;
	size_t size;
	bool no_wait;
};

struct mx_ioctl_passthru_cmd
{
	uint64_t device_addr;
	uint64_t host_addr;
	uint64_t size;
	uint16_t subopcode;
	uint8_t  no_completion;
	uint8_t  status;
};

struct mx_ioctl_protocol_cmd
{
	char __user *buf;
	size_t size;
};

#define MX_IOCTL_MAGIC			'X'
// INTENTIONAL: numbers 1-5 belonged to the removed ioctl mailbox; never reuse them.
#define MX_IOCTL_READ_DATA		_IOW(MX_IOCTL_MAGIC, 6, struct mx_ioctl_data)
#define MX_IOCTL_WRITE_DATA		_IOW(MX_IOCTL_MAGIC, 7, struct mx_ioctl_data)
#define MX_IOCTL_PASSTHRU_CMD		_IOWR(MX_IOCTL_MAGIC, 8, struct mx_ioctl_passthru_cmd)
#define MX_IOCTL_HIO_SEND		_IOW(MX_IOCTL_MAGIC, 9, struct mx_ioctl_protocol_cmd)
#define MX_IOCTL_HIO_RECV		_IOW(MX_IOCTL_MAGIC, 10, struct mx_ioctl_protocol_cmd)
#define MX_IOCTL_SET_COMPUTE_PORT	_IOR(MX_IOCTL_MAGIC, 18, uint64_t)

static_assert(_IOC_NR(MX_IOCTL_READ_DATA)     == 6,  "MX_IOCTL_* changed — update trace.h + ioctl_to_device");
static_assert(_IOC_NR(MX_IOCTL_HIO_RECV)      == 10, "MX_IOCTL_* changed — update trace.h + ioctl_to_device");
static_assert(_IOC_NR(MX_IOCTL_SET_COMPUTE_PORT) == 18, "MX_IOCTL_* changed — update trace.h + mx_ioctl_is_compute_port_cmd");

bool mx_ioctl_is_direct_cmd(unsigned int cmd)
{
	switch (cmd) {
	case MX_IOCTL_READ_DATA:
	case MX_IOCTL_WRITE_DATA:
	case MX_IOCTL_PASSTHRU_CMD:
	case MX_IOCTL_HIO_SEND:
	case MX_IOCTL_HIO_RECV:
		return true;
	default:
		return false;
	}
}

static long ioctl_read_data(struct mx_file_ctx *file_ctx, unsigned long arg)
{
	struct mx_ioctl_data read_data;
	ssize_t ret;

	if (copy_from_user(&read_data, (void __user *)arg, sizeof(read_data)))
		return -EFAULT;

	if (read_data.size == 0 || !read_data.user_addr)
		return -EINVAL;

	ret = read_data_from_device_parallel(file_ctx, (char __user *)read_data.user_addr,
			read_data.size,
			(loff_t *)&read_data.device_addr, IO_OPCODE_DATA_READ);
	if (ret < 0)
		return ret;

	return 0;
}

static long ioctl_write_data(struct mx_file_ctx *file_ctx, unsigned long arg)
{
	struct mx_ioctl_data write_data;
	ssize_t ret;

	if (copy_from_user(&write_data, (void __user *)arg, sizeof(write_data)))
		return -EFAULT;

	if (write_data.size == 0 || !write_data.user_addr)
		return -EINVAL;

	ret = write_data_to_device_parallel(file_ctx,
			(const char __user *)write_data.user_addr, write_data.size,
			(loff_t *)&write_data.device_addr, IO_OPCODE_DATA_WRITE, write_data.no_wait);
	if (ret < 0)
		return ret;

	return 0;
}

static long ioctl_passthru_cmd(struct mx_file_ctx *file_ctx, unsigned long arg)
{
	struct mx_ioctl_passthru_cmd cmd;
	long ret;

	if (copy_from_user(&cmd, (void __user *)arg, sizeof(cmd)))
		return -EFAULT;

	if (cmd.subopcode > 0xF)
		return -EINVAL;
	ret = mx_lease_authorize_memory_cmd(file_ctx, cmd.subopcode);
	if (ret)
		return ret;
	if (cmd.no_completion) {
		ret = mx_lease_authorize_no_completion(file_ctx);
		if (ret)
			return ret;
	}

	ret = submit_passthru_command(file_ctx, cmd.subopcode,
				      cmd.device_addr, cmd.size, cmd.no_completion,
				      &cmd.status, &cmd.host_addr);
	if (ret)
		return ret;

	if (copy_to_user((void __user *)arg, &cmd, sizeof(cmd)))
		return -EFAULT;

	return 0;
}

static long ioctl_hio_protocol(struct mx_file_ctx *file_ctx,
		unsigned long arg, int opcode)
{
	struct mx_ioctl_protocol_cmd cmd;

	if (copy_from_user(&cmd, (void __user *)arg, sizeof(cmd)))
		return -EFAULT;

	if (!cmd.buf)
		return -EINVAL;

	return submit_protocol_transfer(file_ctx, cmd.buf, cmd.size, opcode);
}

bool mx_ioctl_is_compute_port_cmd(unsigned int cmd)
{
	return cmd == MX_IOCTL_SET_COMPUTE_PORT;
}

static long ioctl_set_compute_port(struct mx_file_ctx *file_ctx, unsigned long arg)
{
	u64 __user *out = (u64 __user *)arg;
	u64 result = 0;
	long ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!file_ctx->mx_pdev->ops.set_compute_port)
		return -EOPNOTSUPP;
	if (put_user(result, out))
		return -EFAULT;

	ret = mx_pair_compute_ports(file_ctx->mx_pdev, &result);
	if (ret)
		return ret;
	return put_user(result, out) ? -EFAULT : 0;
}

long mx_compute_port_ioctl(struct mx_file_ctx *file_ctx, unsigned long arg)
{
	long ret;

	trace_mx_dma_ioctl_enter(file_ctx->mx_pdev->dev_id, MX_IOCTL_SET_COMPUTE_PORT);
	ret = ioctl_set_compute_port(file_ctx, arg);
	trace_mx_dma_ioctl_exit(file_ctx->mx_pdev->dev_id, MX_IOCTL_SET_COMPUTE_PORT, ret);
	return ret;
}

long ioctl_to_device(struct mx_file_ctx *file_ctx, unsigned int cmd,
		unsigned long arg)
{
	struct mx_pci_dev *mx_pdev __maybe_unused = file_ctx->mx_pdev;
	long ret;

	trace_mx_dma_ioctl_enter(mx_pdev->dev_id, cmd);

	switch (cmd) {
	case MX_IOCTL_READ_DATA:
		ret = ioctl_read_data(file_ctx, arg);
		break;
	case MX_IOCTL_WRITE_DATA:
		ret = ioctl_write_data(file_ctx, arg);
		break;
	case MX_IOCTL_PASSTHRU_CMD:
		ret = ioctl_passthru_cmd(file_ctx, arg);
		break;
	case MX_IOCTL_HIO_SEND:
		ret = ioctl_hio_protocol(file_ctx, arg, IO_OPCODE_SEND);
		break;
	case MX_IOCTL_HIO_RECV:
		ret = ioctl_hio_protocol(file_ctx, arg, IO_OPCODE_RECV);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	trace_mx_dma_ioctl_exit(mx_pdev->dev_id, cmd, ret);
	return ret;
}
