/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include "coqoshv.h"

#include <asm/io.h>
#include <linux/interrupt.h>
#include <linux/slab.h>

/**
 * struct coqoshv_channel_tx - COQOSHV_CHANNEL_TX private data.
 * @cefd: COQOS CALL eventfd.
 * @gateid: Local gate ID.
 */
struct coqoshv_channel_tx {
	struct coqos_efd cefd;
	unsigned long gateid;
};

/**
 * coqoshv_channel_tx_fn() - EPOLLIN handler function.
 * @cefd: CALL eventfd.
 *
 * Context: Atomic context.
 */
static void coqoshv_channel_tx_fn(struct coqos_efd *cefd)
{
	struct coqoshv_channel_tx *tx =
		container_of(cefd, struct coqoshv_channel_tx, cefd);

	coqoshv_cap_trigger(tx->gateid);
}

/**
 * coqoshv_channel_tx_release() - EPOLLHUP handler function.
 * @cefd: CALL eventfd.
 *
 * Context: Process context.
 */
static void coqoshv_channel_tx_release(struct coqos_efd *cefd)
{
	struct coqoshv_channel_tx *tx =
		container_of(cefd, struct coqoshv_channel_tx, cefd);

	kfree(tx);
}

/**
 * struct coqoshv_channel_rx - COQOSHV_CHANNEL_RX private data.
 * @cefd: COQOS KICK eventfd.
 * @mmio: MMIO device.
 * @irqnum: MMIO device hardware interrupt number.
 */
struct coqoshv_channel_rx {
	struct coqos_efd cefd;
	struct coqoshv_mmio_dev *mmio;
	unsigned int irqnum;
};

/**
 * coqoshv_channel_rx_cv_fn() - COQOS VIRTIO interrupt handler.
 * @irq: Hardware interrupt number.
 * @dev_id: Device private data.
 *
 * Context: Interrupt context.
 */
static irqreturn_t coqoshv_channel_rx_cv_fn(int irq, void *dev_id)
{
	struct coqoshv_channel_rx *rx = dev_id;
	struct coqoshv_mmio_dev *mmio = rx->mmio;
	struct coqos_virtio_header *h = mmio->mem_cached;
	unsigned int vqn, magic, version, transport_features, pending_kicks;

	if (!mmio->cv_kickfd_mask)
		goto on_signal;

	/* sanity checks */
	magic = le32_to_cpu((__force __le32)h->magic);
	if (magic != COQOS_VIRTIO_MAGIC)
		goto on_signal;

	version = le32_to_cpu((__force __le32)h->version);
	if (version != 1)
		goto on_signal;

	transport_features = le32_to_cpu((__force __le32)h->transport_features);
	if (!(transport_features & (1 << COQOS_VIRTIO_F_VQ_MASKS)))
		goto on_signal;

	/*
	 * COQOS VIRTIO Protocol requires the Transport to send an interrupt
	 * when it sets a bit in vq_kick_mask that wasn't set before.
	 *
	 * This leads to extra interrupts if vq_kick_mask is cleared
	 * on every interrupt.
	 *
	 * Optimize this by only clearing bits that have kickfd installed.
	 */
	pending_kicks = le32_to_cpu((__force __le32)atomic_fetch_andnot_relaxed(
		(__force int)cpu_to_le32(mmio->cv_kickfd_mask),
		&h->vq_kick_mask));
	if (!pending_kicks)
		goto on_signal;

	/* TODO
	 * Synchronization of access to the cv_kickfd field in the functions
	 * coqoshv_channel_cv_rx_bind(), coqoshv_channel_cv_rx_release() and
	 * here is required.
	 */
	for (vqn = 0; vqn < 32; vqn++) {
		struct coqos_efd *kickfd = mmio->cv_kickfd[vqn];

		if (kickfd && (pending_kicks & (1 << vqn)))
			coqos_efd_signal(kickfd);
	}

on_signal:
	coqos_efd_signal(&rx->cefd);

	return IRQ_HANDLED;
}

/**
 * coqoshv_channel_rx_mmio_fn() - MMIO interrupt handler.
 * @irq: Hardware interrupt number.
 * @dev_id: Device private data.
 *
 * Context: Interrupt context.
 */
static irqreturn_t coqoshv_channel_rx_mmio_fn(int irq, void *dev_id)
{
	struct coqoshv_channel_rx *rx = dev_id;
	struct coqoshv_mmio_dev *mmio = rx->mmio;
	struct coqoshv_mmio_fake_io_fd *kiofd;
	u64 _val;
	u32 value;
	u16 offset;
	u8 type, length, only_offset_check = 0;

	/*
	 * This function implements the kernel support for per-virtqueue
	 * kick eventfd.
	 *
	 * To avoid costly reads from IO remapped memory, we are
	 * reading whole 32 bit value in single attempt and then
	 * calculate access type, length and offset.
	 */
	value = le32_to_cpu((__force __le32)readl(mmio->mem_noncached +
						  MMIO_FAKE_ACCESS_OFFSET));
	type = value & 0xFF;
	length = (value >> 8) & 0xFF;
	offset = (value >> 16) & 0xFFFF;

	if (type != MMIO_ACCESS_TYPE_WRITE)
		goto on_signal;

	if (offset + length > mmio->mem.size)
		goto on_signal;

	switch (length) {
	case 0:
		only_offset_check = 1;
		break;
	case 1:
		_val = readb(mmio->mem_noncached + offset);
		break;
	case 2:
		_val = readw(mmio->mem_noncached + offset);
		break;
	case 4:
		_val = readl(mmio->mem_noncached + offset);
		break;
	case 8:
		_val = readq(mmio->mem_noncached + offset);
		break;
	default:
		goto on_signal;
	}

	rcu_read_lock();
	list_for_each_entry_rcu(kiofd, &mmio->io_fds, list) {
		if (offset == kiofd->offset) {
			if (only_offset_check || (length == kiofd->len &&
						  _val == kiofd->datamatch)) {
				switch (kiofd->opcode) {
				case COQOSHV_IOFD_TRIGGERFD:
					coqos_efd_signal(&kiofd->cefd);
					writeb(1,
					       mmio->mem_noncached +
						       MMIO_FAKE_ACCESS_OFFSET +
						       offsetof(
							       struct coqoshv_mmio_fake_access,
							       handled));
					break;
				default:
					break;
				}
				rcu_read_unlock();
				goto on_exit;
			}
		}
	}
	rcu_read_unlock();

on_signal:
	coqos_efd_signal(&rx->cefd);
on_exit:
	return IRQ_HANDLED;
}

/**
 * coqoshv_channel_rx_release() - EPOLLHUP handler function.
 * @cefd: KICK eventfd.
 *
 * Context: Process context.
 */
static void coqoshv_channel_rx_release(struct coqos_efd *cefd)
{
	struct coqoshv_channel_rx *rx =
		container_of(cefd, struct coqoshv_channel_rx, cefd);

	free_irq(rx->irqnum, rx);
	kfree(rx);
}

int coqoshv_channel_bind(struct coqoshv_guest_dev *guest,
			 struct coqoshv_mmio_dev *mmio,
			 struct coqoshv_channel __user *uchan)
{
	struct coqoshv_channel chan;
	struct coqoshv_kernel_channel *kchan = mmio->channel;
	int rc;

	if (copy_from_user(&chan, uchan, sizeof(chan)))
		return -EFAULT;

	if (kchan->id != chan.chanid)
		return -EBADF;

	if (chan.flags & COQOSHV_CHANNEL_TX) {
		struct coqoshv_channel_tx *tx;

		tx = kzalloc(sizeof(*tx), GFP_KERNEL);
		if (!tx)
			return -ENOMEM;

		coqos_efd_init_call_fn(&tx->cefd, coqoshv_channel_tx_fn);
		tx->cefd.release = coqoshv_channel_tx_release;
		tx->gateid = kchan->gate_id;

		rc = coqos_efd_bind(&tx->cefd, chan.eventfd);
		if (rc) {
			kfree(tx);
			return rc;
		}
	} else if (chan.flags & COQOSHV_CHANNEL_RX) {
		struct coqoshv_channel_rx *rx;

		rx = kzalloc(sizeof(*rx), GFP_KERNEL);
		if (!rx)
			return -ENOMEM;

		coqos_efd_init_kick(&rx->cefd);
		rx->cefd.release = coqoshv_channel_rx_release;
		rx->mmio = mmio;
		rx->irqnum = kchan->irqnum;

		rc = coqos_efd_bind(&rx->cefd, chan.eventfd);
		if (rc) {
			kfree(rx);
			return rc;
		}

		/*
		 * NOMMIO flag is passed by coqos-virtio protocol implementation
		 * to skip kickfd optimizations.
		 * To maintain compatibility, this flag is used to select
		 * COQOS VIRTIO kickfd optimization instead of
		 * COQOSHV MMIO (fake mmio) kickfd optimization
		 */
		if (chan.flags & COQOSHV_CHANNEL_NOMMIO)
			rc = request_threaded_irq(kchan->irqnum,
						  coqoshv_channel_rx_cv_fn,
						  NULL, 0, NULL, rx);
		else
			rc = request_threaded_irq(kchan->irqnum,
						  coqoshv_channel_rx_mmio_fn,
						  NULL, 0, NULL, rx);

		if (rc) {
			coqos_efd_unbind(&rx->cefd);
			kfree(rx);
			return rc;
		}
	} else {
		return -EINVAL;
	}

	return 0;
}

/**
 * coqoshv_channel_io_release() - EPOLLHUP handler function.
 * @cefd: KICK eventfd.
 *
 * Context: Process context.
 */
static void coqoshv_channel_io_release(struct coqos_efd *cefd)
{
	struct coqoshv_mmio_fake_io_fd *kiofd =
		container_of(cefd, struct coqoshv_mmio_fake_io_fd, cefd);

	write_lock(&kiofd->mmio->io_lock);
	list_del_rcu(&kiofd->list);
	write_unlock(&kiofd->mmio->io_lock);

	kfree(kiofd);
}

int coqoshv_channel_io_bind(struct coqoshv_mmio_dev *mmio,
			    struct coqoshv_io_fd __user *uiofd)
{
	struct coqoshv_io_fd iofd;
	struct coqoshv_mmio_fake_io_fd *kiofd;
	int rc;

	if (copy_from_user(&iofd, uiofd, sizeof(iofd)))
		return -EFAULT;

	if (iofd.flags)
		return -EINVAL;

	if (iofd.opcode != COQOSHV_IOFD_TRIGGERFD)
		return -EINVAL;

	kiofd = kzalloc(sizeof(*kiofd), GFP_KERNEL);
	if (!kiofd)
		return -ENOMEM;

	INIT_LIST_HEAD(&kiofd->list);
	kiofd->offset = iofd.offset;
	kiofd->opcode = iofd.opcode;
	kiofd->len = iofd.len;
	kiofd->datamatch = iofd.datamatch;
	kiofd->mmio = mmio;

	coqos_efd_init_kick(&kiofd->cefd);
	kiofd->cefd.release = coqoshv_channel_io_release;

	rc = coqos_efd_bind(&kiofd->cefd, iofd.eventfd);
	if (rc) {
		kfree(kiofd);
		return rc;
	}

	write_lock(&mmio->io_lock);
	list_add_rcu(&kiofd->list, &mmio->io_fds);
	write_unlock(&mmio->io_lock);

	return 0;
}

/**
 * struct coqoshv_channel_cv_tx - COQOS VIRTIO CALLFD private data.
 * @cefd: COQOS CALL eventfd.
 * @hdr: COQOS VIRTIO ring header area.
 * @vqn: Virtqueue index.
 * @gateid: Local gate ID.
 */
struct coqoshv_channel_cv_tx {
	struct coqos_efd cefd;
	struct coqos_virtio_header *hdr;
	unsigned int vqn;
	unsigned long gateid;
};

/**
 * coqoshv_channel_cv_tx_fn() - EPOLLIN handler function.
 * @cefd: CALL eventfd.
 *
 * Context: Atomic context.
 */
static void coqoshv_channel_cv_tx_fn(struct coqos_efd *cefd)
{
	struct coqoshv_channel_cv_tx *tx =
		container_of(cefd, struct coqoshv_channel_cv_tx, cefd);
	struct coqos_virtio_header *h = tx->hdr;
	unsigned int magic, version, transport_features, pending_calls;

	/* sanity checks */
	magic = le32_to_cpu((__force __le32)h->magic);
	if (magic != COQOS_VIRTIO_MAGIC)
		return;
	version = le32_to_cpu((__force __le32)h->version);
	if (version != 1)
		return;
	transport_features = le32_to_cpu((__force __le32)h->transport_features);
	if (!(transport_features & (1 << COQOS_VIRTIO_F_VQ_MASKS)))
		return;

	pending_calls = le32_to_cpu((__force __le32)atomic_fetch_or_relaxed(
		(__force int)cpu_to_le32(1 << tx->vqn), &h->vq_call_mask));
	if (!(pending_calls & (1 << tx->vqn)))
		coqoshv_cap_trigger(tx->gateid);
}

/**
 * coqoshv_channel_cv_tx_release() - EPOLLHUP handler function.
 * @cefd: CALL eventfd.
 *
 * Context: Process context.
 */
static void coqoshv_channel_cv_tx_release(struct coqos_efd *cefd)
{
	struct coqoshv_channel_cv_tx *tx =
		container_of(cefd, struct coqoshv_channel_cv_tx, cefd);

	kfree(tx);
}

int coqoshv_channel_cv_tx_bind(struct coqoshv_guest_dev *guest,
			       struct coqoshv_mmio_dev *mmio,
			       struct coqoshv_cv_fd __user *ucvfd)
{
	struct coqoshv_cv_fd cvfd;
	struct coqoshv_kernel_channel *kchan = mmio->channel;
	struct coqoshv_channel_cv_tx *tx;
	int rc;

	if (copy_from_user(&cvfd, ucvfd, sizeof(cvfd)))
		return -EFAULT;

	if (cvfd.vqn >= 32)
		return -EINVAL;

	tx = kzalloc(sizeof(*tx), GFP_KERNEL);
	if (!tx)
		return -ENOMEM;

	coqos_efd_init_call_fn(&tx->cefd, coqoshv_channel_cv_tx_fn);
	tx->cefd.release = coqoshv_channel_cv_tx_release;
	tx->hdr = mmio->mem_cached;
	tx->vqn = cvfd.vqn;
	tx->gateid = kchan->gate_id;

	rc = coqos_efd_bind(&tx->cefd, cvfd.fd);
	if (rc)
		kfree(tx);

	return rc;
}

/**
 * struct coqoshv_channel_cv_rx - COQOS VIRTIO KICKFD private data.
 * @cefd: COQOS KICK eventfd.
 * @mmio: MMIO device.
 * @vqn: Virtqueue index.
 */
struct coqoshv_channel_cv_rx {
	struct coqos_efd cefd;
	struct coqoshv_mmio_dev *mmio;
	unsigned int vqn;
};

/**
 * coqoshv_channel_cv_rx_release() - EPOLLHUP handler function.
 * @cefd: KICK eventfd.
 *
 * Context: Process context.
 */
static void coqoshv_channel_cv_rx_release(struct coqos_efd *cefd)
{
	struct coqoshv_channel_cv_rx *rx =
		container_of(cefd, struct coqoshv_channel_cv_rx, cefd);

	rx->mmio->cv_kickfd_mask &= ~(1 << rx->vqn);
	rx->mmio->cv_kickfd[rx->vqn] = NULL;

	kfree(rx);
}

int coqoshv_channel_cv_rx_bind(struct coqoshv_mmio_dev *mmio,
			       struct coqoshv_cv_fd __user *ucvfd)
{
	struct coqoshv_cv_fd cvfd;
	struct coqoshv_channel_cv_rx *rx = NULL;
	int rc;

	if (copy_from_user(&cvfd, ucvfd, sizeof(cvfd)))
		return -EFAULT;

	if (cvfd.vqn >= 32)
		return -EINVAL;

	if (cvfd.fd != -1) {
		rx = kzalloc(sizeof(*rx), GFP_KERNEL);
		if (!rx)
			return -ENOMEM;

		coqos_efd_init_kick(&rx->cefd);
		rx->cefd.release = coqoshv_channel_cv_rx_release;
		rx->mmio = mmio;
		rx->vqn = cvfd.vqn;

		rc = coqos_efd_bind(&rx->cefd, cvfd.fd);
		if (rc) {
			kfree(rx);
			return rc;
		}
	}

	if (rx) {
		mmio->cv_kickfd_mask |= (1 << cvfd.vqn);
		mmio->cv_kickfd[cvfd.vqn] = &rx->cefd;
	} else {
		mmio->cv_kickfd_mask &= ~(1 << cvfd.vqn);
		mmio->cv_kickfd[cvfd.vqn] = NULL;
	}

	return 0;
}
