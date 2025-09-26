/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#ifndef _COQOSHV_H
#define _COQOSHV_H

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/of.h>
#include <linux/platform_device.h>

#include <uapi/linux/coqoshv.h>
#include <common/coqos-cdev.h>
#include <common/coqos-efd.h>
#include <common/coqos-mem.h>

#ifndef DRIVER_VERSION
#define DRIVER_VERSION "1.9.0 or higher"
#endif

/**
 * struct coqoshv_guest_dev - COQOSHV virtual guest context.
 * @pdev: Platform device corresponding to the device tree node.
 * @id: Virtual guest ID (default 0).
 * @cdev: COQOS character device (/dev/coqoshv{guest->id}).
 * @channels: List of channels for communication with the outside world.
 * @channel_next_id: Next available channel ID.
 * @mmios: List of MMIO devices provided to the virtual guest.
 * @mmio_next_id: Next available MMIO device ID.
 * @mmio_lock: Used to protect the 'filep' field in MMIO devices.
 * @iommu: vIOMMU instance.
 * @regions: Physical regions representing virtual guest memory.
 * @nregions: Number of memory regions.
 * @use_unified_region: Use the unified memory region for vIOMMU endpoints.
 *
 * An instance of this structure is created for each virtual guest who needs to
 * provide VIRTIO devices or other virtual services.
 *
 * The @channels field contains a list of channel objects that are used to
 * communicate with the outside world (other VM, UniKraft, TrustZone, etc), and
 * can be tied to either hardware interrupts (either send or receive) or
 * hypercalls.
 *
 * VIRTIO devices are provided via the VIRTIO MMIO transport, and the @mmios
 * field contains all MMIO devices available to the virtual guest.
 *
 * VIRTIO device processes communicate with the driver via the @cdev character
 * device using the COQOSHV IOCTL protocol (see include/uapi/linux/coqoshv.h).
 *
 * The virtual guest memory is represented by the @regions field. These regions
 * are intended to be mapped to userspace under the control of the @iommu
 * instance.
 *
 * The virtual guest configuration is provided through the device tree, and a
 * separate structure is created for each of the following nodes:
 *
 *     coqoshv@XXXXXXXX {
 *         compatible = "coqos,guest";
 *         ...
 *     };
 *
 * The @pdev field represents the platform device created for such node.
 */
struct coqoshv_guest_dev {
	struct platform_device *pdev;
	unsigned int id;
	struct coqos_cdev *cdev;
	struct list_head channels;
	unsigned int channel_next_id;
	struct list_head mmios;
	unsigned int mmio_next_id;
	struct mutex mmio_lock;
	struct coqos_iommu *iommu;
	struct coqos_mem_region *regions;
	unsigned int nregions;
	int use_unified_region : 1;
};

/**
 * struct coqoshv_kernel_channel - Communication channel.
 * @list: Position in the channel list (guest->channels).
 * @id: Channel ID.
 * @gate_id: Hypercall gateway ID.
 * @fake_mmio_gate_id: FAKE MMIO hypercall gateway ID (reported to and used by
 *                     the virtio-mmio driver).
 * @irqnum: Hardware interrupt number.
 *
 * The communication channel object is a bi-directional channel for sending and
 * receiving notifications from the outside world (other VMs, UniKraft,
 * TrustZone, etc). It consists of two main parts:
 *
 *   @gate_id: Contains hypercall gateway ID for sending TX notifications.
 *
 *   @irqnum: Hardware interrupt number for receiving RX notifications.
 *
 * Channel configuration is provided through the device tree. It can be
 * specified in one of two possible ways.
 *
 *   1) Channel structures are created based on information from the following
 *      nodes:
 *
 *          devices@XXXXXXXX {
 *              compatible = "coqos,coqos-virtio-devices";
 *              ...
 *          };
 *
 *   2) [DEPRECATED] A separate channel structure is created for each of the
 *      following nodes:
 *
 *          channel@X {
 *              ...
 *          };
 */
struct coqoshv_kernel_channel {
	struct list_head list;
	unsigned int id;
	unsigned int gate_id;
	unsigned int fake_mmio_gate_id;
	unsigned int irqnum;
};

/**
 * struct coqoshv_mmio_dev - COQOSHV VIRTIO MMIO device context.
 * @list: Position in the MMIO device list (guest->mmios).
 * @filep: Character device file to which the device is bound (NULL = unbound).
 * @id: Device ID.
 * @tag: Device tag (default is COQOSHV_MMIO_TAG_GENERIC(-1)).
 * @iommu_ep_tag: Optional IOMMU endpoint ID, which is used when the device has
 *                a non-unique @tag value. If this value is not specified,
 *                the @tag value is used as the endpoint ID (default).
 * @channel_id: Device channel ID.
 * @channel: Device channel.
 * @mem: Device memory region.
 * @mem_noncached: Virtual address of device memory, mapped in non-cached mode.
 * @mem_cached: Virtual address of device memory, mapped in cached mode.
 * @io_fds: List of eventfds for FAKE MMIO notifications.
 * @io_lock: Protects @io_fds.
 * @cv_kickfd: KICK eventfds used when the VQ_MASK feature of the COQOS VIRTIO
 *             protocol is negotiated.
 * @cv_kickfd_mask: Bitmask for @cv_kickfd (0: has no eventfd, 1: has eventfd).
 * @shmems: VIRTIO MMIO shared memory regions.
 *
 * Here, the MMIO device object is designed to either expose a VIRTIO device via
 * the VIRTIO MMIO transport, or to help implement a general purpose MMIO device
 * in user space.
 *
 * Each MMIO device is intended to be used by a single device process in
 * exclusive mode. The process can either request the assignment of the next
 * free device, or specify a @tag to request a device with a specific physical
 * address (if needed). The binding of MMIO devices to processes is tracked
 * through the @filep field, all accesses to which must be protected by the
 * guest->mmio_lock mutex.
 *
 * @channel is used to communicate with the driver side.
 *
 * The MMIO device can be used in one of two modes (which is chosen by the
 * device process). And depending on the mode, some fields can also be used
 * differently:
 *
 *   FAKE MMIO mode
 *   --------------
 *
 *     @mem represents a device memory region whose register format is described
 *     in the VIRTIO MMIO specification. @mem_noncached is used and points to
 *     this memory area.
 *
 *     For process notifications, @io_fds are used, which are bound to certain
 *     registers in @mem. Thus, notifications are not sent for all accesses to
 *     the MMIO device registers, but only for which eventfd has been set. This
 *     is called "kick optimization" for FAKE MMIO.
 *
 *   COQOS VIRTIO mode
 *   -----------------
 *
 *     @mem contains COQOS VIRTIO rings whose register format is described in
 *     the COQOS VIRTIO specification. @mem_cached is used and points to this
 *     memory area, which is shared between user, kernel and UniKraft spaces.
 *
 *     If the VQ_MASK protocol feature is negotiated, then @cv_kickfd is used
 *     for process notifications. In this case, notifications are sent only for
 *     those updated virtqueues for which the bit in @cv_kickfd_mask has been
 *     set. This is called "kick optimization" for COQOS VIRTIO.
 *
 * MMIO device configuration is provided through the device tree. It can be
 * specified in one of two possible ways.
 *
 *   1) MMIO device structures are created based on information from the
 *      following nodes:
 *
 *          devices@XXXXXXXX {
 *              compatible = "coqos,coqos-virtio-devices";
 *              ...
 *          };
 *
 *   2) [DEPRECATED] A separate MMIO device structure is created for each of the
 *      following nodes:
 *
 *          mmio@XXXXXXXX {
 *              compatible = "coqoshv,mmio";
 *              ...
 *          };
 */
struct coqoshv_mmio_dev {
	struct list_head list;
	struct file *filep;
	unsigned int id;
	unsigned int tag;
	unsigned int iommu_ep_tag;
	unsigned int channel_id;
	struct coqoshv_kernel_channel *channel;
	struct coqos_mem_region mem;
	void __iomem *mem_noncached;
	void *mem_cached;
	struct list_head io_fds;
	rwlock_t io_lock;
	struct coqos_efd *cv_kickfd[32];
	unsigned int cv_kickfd_mask;
	struct list_head shmems;
};

/**
 * struct coqoshv_mmio_shmem - Shared memory region for the MMIO device.
 * @list: Position in the shared memory region list (mmio->shmems).
 * @id: Region ID.
 * @address: Region start address (GPA).
 * @size: Region size.
 *
 * Well, nobody knows what this shared region actually is, except Vulkan-guys,
 * who needs it for the GPU device.
 *
 * Region configuration is provided through the device tree. It can be specified
 * in one of two possible ways.
 *
 *   1) Shared memory region structures are created based on information from
 *      the following nodes:
 *
 *          shmem@XXXXXXXX {
 *              compatible = "coqos,shared-memory-region";
 *              ...
 *          };
 *
 *   2) [DEPRECATED] Shared memory region structures are created based on
 *      information from the following nodes:
 *
 *          shmem0: shmem@XXXXXXXX {
 *              ...
 *          };
 *
 *          mmio@XXXXXXXX {
 *              compatible = "coqoshv,mmio";
 *              shmem = <&shmem0>;
 *              ...
 *          };
 */
struct coqoshv_mmio_shmem {
	struct list_head list;
	unsigned int id;
	unsigned long address;
	unsigned long size;
};

/* The MMIO fake access structure is at device reg address + defined offset */
#define MMIO_FAKE_ACCESS_OFFSET 0x200u

/* MMIO access direction (read or write) */
#define MMIO_ACCESS_TYPE_WRITE 2u
#define MMIO_ACCESS_TYPE_READ 4u

/**
 * struct coqoshv_mmio_fake_access - Details of access to the VIRTIO device via
 *                                   FAKE MMIO.
 * @type: Hardware register access type (MMIO_ACCESS_TYPE_XXX).
 * @length: Size of the operation when accessing (1, 2, 4 or 8 bytes).
 * @offset: Offset within VIRTIO MMIO register range.
 * @handled: True (!= 0) after device handled the request.
 * @challenge: Challenge for alive check.
 * @response: Response for alive check.
 * @minor_version: FAKE MMIO version.
 * @gate_id: Hypercall gateway ID to be used to notifiy device.
 *
 * VIRTIO devices are provided to the virtual guest via VIRTIO MMIO transport.
 * The first implementation of COQOS VIRTIO devices used the FAKE MMIO protocol
 * to handle accesses to the VIRTIO MMIO registers from the driver side. This
 * protocol was used to emulate hypervisor traps that were not previously
 * supported in COQOSHV, and required modification of the virtio-mmio bus driver
 * in the virtual guest. As soon as the COQOSHV got support for synchronous
 * exceptions, it was superseded by the COQOS VIRTIO protocol, which is used in
 * modern versions of COQOS VIRTIO devices.
 *
 * @challenge and @response are used by the device and driver for a special
 * ping-pong scheme that is designed to solve the problem of stale memory.
 */
struct coqoshv_mmio_fake_access {
	u8 type;
	u8 length;
	u16 offset;
	u8 handled;
	u8 challenge;
	u8 response;
	u8 minor_version;
	u32 gate_id;
};

/**
 * struct coqoshv_mmio_fake_io_fd - FAKE MMIO eventfd private data.
 * @list: Position in the notification list (mmio->io_fds).
 * @mmio: MMIO device to which this eventfd is bound.
 * @cefd: COQOS KICK eventfd.
 * @datamatch: Data that must be matched to trigger the notification.
 * @offset: MMIO register offset.
 * @len: Length of MMIO register access.
 * @opcode: Operation to be performed (COQOSHV_IOFD_XXX).
 *
 * If, when writing to the (FAKE) MMIO register, which is located at the
 * @offset, the written data matches the @datamatch, and its length is equal to
 * @len, then the @opcode operation is performed.
 *
 * Currently only one operation exists and is supported - COQOSHV_IOFD_TRIGGERFD
 * (sending an eventfd notification to a process). Thus, these special I/O fds
 * are used only for the FAKE MMIO kick optimization.
 */
struct coqoshv_mmio_fake_io_fd {
	struct list_head list;
	struct coqoshv_mmio_dev *mmio;
	struct coqos_efd cefd;
	unsigned long datamatch;
	unsigned int offset;
	unsigned int len;
	unsigned int opcode;
};

#define COQOS_VIRTIO_MAGIC 0xC0C05710LU
#define COQOS_VIRTIO_F_VQ_MASKS 2

/**
 * struct coqos_virtio_header - COQOS VIRTIO protocol header area.
 * @magic: = COQOS_VIRTIO_MAGIC
 * @version: Protocol version.
 * @device_features: Protocol features supported by the Device.
 * @transport_features: Protocol features supported by the Transport.
 * @errors: Number of protocol errors.
 * @restarts: Number of protocol restarts.
 * @warnings: Number of protocol warnings.
 * @vq_kick_mask: Pending available buffer notifications.
 * @vq_call_mask: Pending used buffer notifications.
 * @reserved: For the future use.
 *
 * See the COQOS VIRTIO specification for more details.
 */
struct coqos_virtio_header {
	u32 magic;
	u32 version;
	u32 device_features;
	u32 transport_features;
	u32 errors;
	u32 restarts;
	u32 warnings;
	atomic_t vq_kick_mask;
	atomic_t vq_call_mask;
	u32 reserved[23];
};

#if defined(CONFIG_ARM64) && !defined(__ASSEMBLY__)
/* HVC service command */
#define HVC_COQOSHV 0xba71
/* HVC trigger capability (e.g. interrupt injection) */
#define HVC_P_TRIGGER_CAP 0x1
/* Default base function ID for hypercalls on ARM. Constants of kind
 * COQOSHV_FN_OFFS_* are added to this value to retrieve the function ID for
 * the respective hypercall.
 */
#define COQOSHV_BASE_FN_ID 0x86000000u
#define COQOSHV_EC_OK 0

static inline uint64_t coqoshv_hypcall1(uint64_t code, uint64_t arg1)
{
	register uint64_t retcode asm("x0");
	register uint64_t x0 asm("x0") = code;
	register uint64_t x1 asm("x1") = arg1;
	asm volatile("hvc #%[value]"
		     : "=r"(retcode)
		     : "r"(x0), "r"(x1), [value] "i"(HVC_COQOSHV)
		     : "memory");
	return retcode;
}

static inline uint64_t coqoshv_hypcall3(uint64_t fn_id, uint64_t arg1,
					uint64_t arg2, uint64_t arg3)
{
	register uint64_t retcode asm("x0");
	register uint64_t x0 asm("x0") = COQOSHV_BASE_FN_ID + fn_id;
	register uint64_t x1 asm("x1") = arg1;
	register uint64_t x2 asm("x2") = arg2;
	register uint64_t x3 asm("x3") = arg3;
	asm volatile("hvc #%[value]"
		     : "=r"(retcode)
		     : "r"(x0), "r"(x1), "r"(x2),
		       "r"(x3), [value] "i"(HVC_COQOSHV)
		     : "memory");
	return retcode;
}

#define COQOSHV_FN_OFFS_STM 4u
#define COQOSHV_HYPCALL_STM_UPDATE_CONFIG 1u

static inline long
coqoshv_update_stm_trigger(struct coqoshv_trace_stm_update *up)
{
	int64_t res = 0;

	res = coqoshv_hypcall3(COQOSHV_FN_OFFS_STM,
			       COQOSHV_HYPCALL_STM_UPDATE_CONFIG, up->offset,
			       up->size);

	if (res >= 0) {
		up->slot = res;
		res = COQOSHV_EC_OK;
	}

	return res;
}

static inline uint64_t coqoshv_cap_trigger(uint64_t gateid)
{
	return coqoshv_hypcall1(HVC_P_TRIGGER_CAP, gateid);
}

#else
static inline uint64_t coqoshv_cap_trigger(uint64_t gateid)
{
	return 0;
}
#endif /* CONFIG_ARM64 && !__ASSEMBLY__ */

extern const struct attribute_group *coqoshv_groups[];
extern const struct file_operations coqoshv_cdev_fops;

/**
 * coqoshv_dt_parse() - Parse the driver configuration in the device tree.
 * @pdev: Platform device corresponding to the device tree node.
 *
 * The function is intended to be called from the probe() function to get the
 * configuration from the device tree and initialize the associated driver
 * structures.
 *
 * Context: Any context that permits to sleep.
 * Return: 0 on success, -errno on failure.
 */
int coqoshv_dt_parse(struct platform_device *pdev);

int coqoshv_channel_bind(struct coqoshv_guest_dev *guest,
			 struct coqoshv_mmio_dev *mmio,
			 struct coqoshv_channel __user *uchan);

int coqoshv_channel_io_bind(struct coqoshv_mmio_dev *mmio,
			    struct coqoshv_io_fd __user *uiofd);

int coqoshv_channel_cv_tx_bind(struct coqoshv_guest_dev *guest,
			       struct coqoshv_mmio_dev *mmio,
			       struct coqoshv_cv_fd __user *ucvfd);

int coqoshv_channel_cv_rx_bind(struct coqoshv_mmio_dev *mmio,
			       struct coqoshv_cv_fd __user *ucvfd);

#endif /* _COQOSHV_H */
