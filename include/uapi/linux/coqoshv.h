/*
 * SPDX-License-Identifier: GPL-2.0 with Linux-syscall-note
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#ifndef _UAPI__COQOSHV_H
#define _UAPI__COQOSHV_H

#include <linux/types.h>

#if !defined(__cplusplus) && !defined(static_assert)
#define static_assert _Static_assert
#endif

/* Channel direction flags */
#define COQOSHV_CHANNEL_TX 0x00000001 /* Send an interrupt */
#define COQOSHV_CHANNEL_RX 0x00000002 /* Recv irq with COQOSHV (fake) MMIO */
#define COQOSHV_CHANNEL_NOMMIO 0x00000004 /* Turn off COQOSHV (fake) MMIO */

/* Maximum of guest memory regions
 * for a single COQOSHV_CREATEDMABUF ioctl call */
#define COQOSHV_MAX_MEMDATA_ENTRIES 16384

/* Maximum size of guest module version for COQOSHV_ID call */
#define COQOSHV_MAX_GUEST_VERSION 40

/**
 * struct coqoshv_dmabuf_data - ioctl parameter for COQOSHV_CREATEDMABUF.
 * @sg_list_addr: base address of 'struct coqoshv_mem_data'
 * @sg_elem_count: number of 'struct coqoshv_mem_data' entries
 * @flags: access rights flag. Possible values O_RDONLY, O_WRONLY or O_RDWR
 * @fd: dmabuf associated file descriptor. Should be zero
 * @size: size of mapped memory area. Should be zero
 * @attrs: dmabuf memory attributes.
 * @pad: padding bytes. Data has to be 8 bytes aligned
 *
 * Passed to the kernel via the COQOSHV_CREATEDMABUF ioctl that allows
 * associating an fd file descriptor with the dma buf object.
 * After the ioctl call, the caller can share the fd with other instances,
 * which can import it and have DMA access to guest memory regions.
 * On success 0 is returned.
 *
 * When COQOSHV_DMABUF_ATTR_FORCE_COHERENT passed to COQOSHV_CREATEDMABUF ioctl,
 * DMA-Buf will be allocated with DMA_ATTR_FORCE_COHERENT kernel attribute and
 * can be used to force a buffer to be mapped as IO coherent. This feature
 * available on Qualcomm MSM kernels only and should have no effect with generic
 * kernels.
 *
 * When COQOSHV_DMABUF_ATTR_DONT_SKIP_CPU_SYNC passed to COQOSHV_CREATEDMABUF
 * ioctl, DMA-Buf will be allocated without DMA_ATTR_SKIP_CPU_SYNC kernel
 * attribute, enabled by default. It can prevent skipping of synchronization
 * of the CPU cache for the given buffer with 'device' domain.
 *
 * When COQOSHV_DMABUF_ATTR_CPU_NONCACHEABLE is passed to COQOSHV_CREATEDMABUF
 * ioctl, DMA-Buf will not have ION_FLAG_CACHED flag that tells whether the
 * buffer should be CPU cacheable. Mapping cacheable buffers will involve
 * built-in cache coherency mechanisms depending on either hardware or device
 * driver capabilities. Note that this flag is not completely orthogonal to
 * COQOSHV_DMABUF_ATTR_DONT_SKIP_CPU_SYNC and depending on device driver
 * importing the buffer, they can have overlapping effects. The feature only
 * makes difference for Qualcomm MSM kernels that rely upon ION' ION_FLAG_CACHED
 * flag, and will be a no-op with generic kernels.
 */
struct coqoshv_dmabuf_data {
	__u64 sg_list_addr; /* IN: */
	__u32 sg_elem_count; /* IN: */
	__u32 flags; /* IN: */
	__s32 fd; /* OUT: */
	__u32 reserved_align_1;
	__u64 size; /* OUT: */

#define COQOSHV_DMABUF_ATTR_FORCE_COHERENT (1 << 0)
#define COQOSHV_DMABUF_ATTR_DONT_SKIP_CPU_SYNC (1 << 1)
#define COQOSHV_DMABUF_ATTR_CPU_NONCACHEABLE (1 << 2)

#define COQOSHV_DMABUF_SUPPORTED_ATTRS            \
	(COQOSHV_DMABUF_ATTR_FORCE_COHERENT |     \
	 COQOSHV_DMABUF_ATTR_DONT_SKIP_CPU_SYNC | \
	 COQOSHV_DMABUF_ATTR_CPU_NONCACHEABLE)

	__u32 attrs; /* IN */
	__u8 pad[36]; /* Reserved for future use */
};
static_assert(sizeof(struct coqoshv_dmabuf_data) == 72, "");

/**
 * struct coqoshv_mem_data - parameter needed for COQOSHV_CREATEDMABUF ioctl.
 * @addr: guest physical address of memory region
 * @length: length of memory region
 * @padding: padding bytes
 *
 * Structure which holds information about guest memory region.
 * For every region addr and length parameters are obligatory.
 * Address of this structure has to be copied to sg_list_addr parameter,
 * so the module could copy the struct coqoshv_mem_data to the kernel space.
 *
 */
struct coqoshv_mem_data {
	__u64 addr; /* IN: */
	__u32 length; /* IN: */
	__u32 padding; /* Reserved for future use */
};
static_assert(sizeof(struct coqoshv_mem_data) == 16, "");

/**
 * struct coqoshv_channel - ioctl parameters for COQOSHV_BINDCHANNEL.
 * @eventfd: number of the eventfd file descriptor to assign
 * @chanid: ID of the channel in the in the device tree structure
 * @flags: must be one of COQOSHV_CHANNEL_TX or COQOSHV_CHANNEL_RX
 * @pad: padding, must also be empty
 *
 * Passed to the kernel via the COQOSHV_BINDCHANNEL ioctl that allows
 * associating an eventfd file descriptor with an interrupt injection or
 * receiving capability. On success 0 is returned.
 *
 * If the COQOSHV_CHANNEL_TX flag is set:
 * After assigning the eventfd to the given irq, writing to the eventfd will
 * trigger a hypervisor SYS_CAP_TRIGGER on the gateid specified in the device
 * tree.
 *
 * If the COQOSHV_CHANNEL_RX flag is set:
 * Assigns an eventfd to an interrupt line and the eventfd is signaled every
 * time the interrupt is triggered. Reading from the eventfd, depending on the
 * arguments used to create the eventfd, will block until an interrupt is
 * triggered.
 *
 */
struct coqoshv_channel {
	__u32 eventfd; /* IN */
	__u32 chanid; /* IN */
	__u32 flags; /* IN */
	__u8 pad[16]; /* Reserved for future use */
};
static_assert(sizeof(struct coqoshv_channel) == 28, "");

#define COQOSHV_IOFD_TRIGGERFD 0x01

/**
 * struct coqoshv_io_fd - ioctl parameters for COQOSHV_ADDIOFD
 * @offset: offset within mmio register
 * @len: length of mmio access at given offset
 * @datamatch: data to be matched against value read at offset
 * @mmio_id: ID of MMIO device in the device tree structure
 * @eventfd: number of the eventfd file descriptor to wakeup on access
 * @flags: flags associate with operation. Must be zero for now.
 * @opcode: operation to be performed on eventfd if condition meet.
 * @pad: padding, must also be empty
 *
 * Passed to the kernel via the COQOSHV_ADDIOFD ioctl that allows
 * associating an eventfd file descriptor with valid virtqueue number.
 * On success 0 is returned.
 */
struct coqoshv_io_fd {
	__u64 datamatch; /* IN */
	__u32 offset; /* IN */
	__u32 len; /* IN */
	__u32 mmio_id; /* IN */
	__s32 eventfd; /* IN */
	__u32 flags; /* IN */
	__u32 opcode; /* IN */
	__u8 pad[32]; /* Reserved for future use */
};
static_assert(sizeof(struct coqoshv_io_fd) == 64, "");

/**
 * struct coqoshv_memregion - ioctl parameters for COQOSHV_MEMREGION.
 * @address: physical guest address offset
 * @size: size of the memory region
 * @index: requested region index
 * @flags: flags, should be a combination of COQOSHV_MEMREG_SUPPORTED_FLAGS
 * @fd: memory region file descriptor
 *
 * Can be used to retrieve information about remote guest memory regions.
 * Iterate through the index parameter starting from 0 until -ENOENT is
 * returned. On success 0 is returned.
 *
 * If the COQOSHV_MEMREG_FD flag is specified, a file descriptor will be
 * created. This file descriptor can then be passed between processes.
 *
 * If the COQOSHV_MEMREG_HUGEPAGE flag is also specified, the response contains
 * the `page_size` and `offset` to be used to calculate the correct length and
 * offset when calling mmap():
 *
 *   mmap_offset = ROUND_DOWN(offset, page_size);
 *   mmap_length = ROUND_UP((offset — mmap_offset) + size, page_size);
 *
 *   va = mmap(fd, mmap_length, mmap_offset)
 *          + (offset — mmap_offset);
 */
struct coqoshv_memregion {
	__u64 address; /* OUT */
	__u64 size; /* OUT */
	__u32 index; /* IN */

#define COQOSHV_MEMREG_FD (1 << 0)
/* Will be removed after the integration of the user-space part */
#define COQOSHV_MEMREG_OFFSET (1 << 1)
#define COQOSHV_MEMREG_HUGEPAGE (1 << 1)

#define COQOSHV_MEMREG_SUPPORTED_FLAGS \
	(COQOSHV_MEMREG_FD | COQOSHV_MEMREG_HUGEPAGE)

	__u32 flags; /* IN */
	__u32 fd; /* OUT, filled in only if flags & COQOSHV_MEMREG_FD */
	__u32 page_size; /* OUT, filled in only if (COQOSHV_MEMREG_FD | COQOSHV_MEMREG_HUGEPAGE) */
	__u64 offset; /* OUT, filled in only if (COQOSHV_MEMREG_FD | COQOSHV_MEMREG_HUGEPAGE) */
	__u8 pad[24]; /* Reserved for future use */
};
static_assert(sizeof(struct coqoshv_memregion) == 64, "");

/**
 * struct coqoshv_mmiocap - ioctl parameters for COQOSHV_VIRTIOMMIOCAP.
 * @mmap_size: size of MMIO region
 * @gate_id: gate index to be passed to a remote guest
 * @id: index of MMIO instance
 * @chanid: channel index binded to MMIO instance
 * @flags: flags, should be a combination of COQOSHV_MMIOCAP_SUPPORTED_FLAGS
 * @tag: MMIO device tag
 *
 * Call is intended to return an MMIO instance description bound to a channel.
 * MMIO region is described in the DTS tree. Gate index is passed to the remote
 * guest. The MMIO index is used to calculate offset for mmaping MMIO region.
 * It can be called multiple times. Will always return first free MMIO region.
 * If no free region could be found -ENODEV is returned. On success 0 is
 * returned.
 *
 * MMIO device tag (default is GENERIC) is used to bind together correct BE and
 * FE sides in case, when FE is declared not as standard "virtio,mmio" device
 * tree node.
 */
struct coqoshv_mmiocap {
	__u64 mmap_size; /* OUT */
	__u32 gate_id; /* OUT */
	__u32 id; /* OUT */
	__u32 chanid; /* OUT */

#define COQOSHV_MMIOCAP_TAGGED (1 << 0)

#define COQOSHV_MMIOCAP_SUPPORTED_FLAGS (COQOSHV_MMIOCAP_TAGGED)

	__u32 flags; /* IN */
	__u32 tag; /* IN, evaluated only if flags & COQOSHV_MMIOCAP_TAGGED */
	__u8 pad[100]; /* Reserved for future use */
};
static_assert(sizeof(struct coqoshv_mmiocap) == 128, "");

/**
 * struct shmem_entry: one or more entries of this structure are placed
 *                     sequentially at shm_buff field of ioctl parameters
 *                     for COQOSHV_VIRTIOSHMEM.
 * @addr: Physical address of shared memory region.
 * @len: size of shared memory region.
 * @shmid: unique identifier of shared memory region.
 */
struct shmem_entry {
	__u64 addr; /* OUT */
	__u64 len; /* OUT */
	__u32 shmid; /* OUT */
	__u8 pad[4]; /* Reserved for future use */
};
static_assert(sizeof(struct shmem_entry) == 24, "");

/**
 * struct coqoshv_shmem - ioctl parameters for COQOSHV_VIRTIOSHMEM.
 * @mmio_id: index of MMIO instance
 * @count: no. of shared regions associated with MMIO instance
 * @shm_buff: pointer to a user-allocated buffer where 'shmem_entry' structures
 *	      will be stored sequentially.
 *
 * Call is intended to return all shared memory regions associated with given
 * MMIO channel. Shared memory regions are described in the DTS tree.
 * This ioctl is called twice by user-space. In first call, pass count as 0x0
 * so that driver will fill in shared regions count associated with given mmio.
 * On second call, pass correct value of count and driver will fill in shared
 * regions' details in shm_buff. If no shared region could be found count of 0
 * is returned. On success 0 is returned.
 */
struct coqoshv_shmem {
	__u32 mmio_id; /* IN */
	__u32 count; /* IN/OUT */
	__u64 shm_buff; /* OUT */
};
static_assert(sizeof(struct coqoshv_shmem) == 16, "");

/**
 * struct coqoshv_mmiofd - ioctl parameters for COQOSHV_MMIOFD.
 * @mmio_id: index of MMIO instance
 * @flags: file descriptor flags, like in open()
 *
 * Call returns a new file descriptor associated with MMIO instance. Mapping
 * this file descriptor with mmap() allows accessing the MMIO area.
 *
 * if O_DSYNC is supplied in flags, the area will be mapped as
 * non-cached, otherwise it will be mapped as cached.
 */
struct coqoshv_mmiofd {
	__u32 mmio_id; /* IN */
	__u32 flags; /* IN */
};
static_assert(sizeof(struct coqoshv_mmiofd) == 8, "");

/**
 * struct coqoshv_cv_fd - ioctl parameters for COOQSH_CV_KICKFD
 * and COOQSH_CV_CALLFD
 * @mmio_id: index of MMIO instance
 * @vqn: Virtqueue number (0..31)
 * @fd: eventfd to receive available buffer notifications or sending used buffer notification for
 * virtio device(-1 to disable)
 */
struct coqoshv_cv_fd {
	__u32 mmio_id; /* IN */
	__u32 vqn; /* IN */
	__s32 fd; /* IN */
};
static_assert(sizeof(struct coqoshv_cv_fd) == 12, "");

/* Domain attaching flags */
enum {
	/* Endpoints attached to this domain are in bypass mode. */
	VIRTIO_IOMMU_ATTACH_F_BYPASS = (1 << 0),
	/* Supported flags */
	VIRTIO_IOMMU_ATTACH_F_SUPPORTED = VIRTIO_IOMMU_ATTACH_F_BYPASS,
};

/**
 * struct coqoshv_iommu_attach - support virtio IOMMU ATTACH request
 * @domain: domain from ATTACH request message
 * @endpoint: unique device id from ATTACH request message (MMIO tag number)
 */
struct coqoshv_iommu_attach {
	__u32 domain; /* IN */
	__u32 endpoint; /* IN */
};
static_assert(sizeof(struct coqoshv_iommu_attach) == 8, "");

/**
 * struct coqoshv_iommu_detach - support virtio IOMMU DETACH request
 * @domain: domain from DETACH request message
 * @endpoint: unique device id from ATTACH request message (MMIO tag number)
 */
struct coqoshv_iommu_detach {
	__u32 domain; /* IN */
	__u32 endpoint; /* IN */
};
static_assert(sizeof(struct coqoshv_iommu_detach) == 8, "");

/* Address range mapping flags */
enum {
	/* Read access is allowed */
	VIRTIO_IOMMU_MAP_F_READ = (1 << 0),
	/* Write access is allowed */
	VIRTIO_IOMMU_MAP_F_WRITE = (1 << 1),
	/* Accesses are to memory-mapped I/O device */
	VIRTIO_IOMMU_MAP_F_MMIO = (1 << 2),
	/* Supported flags */
	VIRTIO_IOMMU_MAP_F_SUPPORTED =
		(VIRTIO_IOMMU_MAP_F_READ | VIRTIO_IOMMU_MAP_F_WRITE |
		 VIRTIO_IOMMU_MAP_F_MMIO),
};

/**
 * struct coqoshv_iommu_map - support virtio IOMMU MAP request
 * @domain: domain from MAP request message
 * @flags: flags from MAP request message
 * @virt_start: First driver virtual address from MAP request message
 * @virt_end: Last driver virtual address from MAP request message
 * @phys_start: Guest physical addresss from MAP request message
 */
struct coqoshv_iommu_map {
	__u32 domain; /* IN */
/* COQOSHV_IOMMU_MAP_F_XXX must map VIRITO_IOMMU_MAP_F_XXX */
#define COQOSHV_IOMMU_MAP_F_READ (1UL << 0)
#define COQOSHV_IOMMU_MAP_F_WRITE (1UL << 1)
	__u32 flags; /* IN */
	__u64 virt_start; /* IN */
	__u64 virt_end; /* IN */
	__u64 phys_start; /* IN */
};
static_assert(sizeof(struct coqoshv_iommu_map) == 32, "");

/**
 * struct coqoshv_iommu_unmap - support virtio IOMMU UNMAP request
 * @domain: domain from UNMAP request message
 * @virt_start: First driver virtual address from UNMAP request message
 * @virt_end: Last driver virtual address from UNMAP request message
 */
struct coqoshv_iommu_unmap { /* Used by IOMMU device */
	__u32 domain; /* IN */
	__u32 align_1;
	__u64 virt_start; /* IN */
	__u64 virt_end; /* IN */
};
static_assert(sizeof(struct coqoshv_iommu_unmap) == 24, "");

/**
 * struct coqoshv_iommu_range - an address range, either virtual or physical
 * @start: First virtual or physical address
 * @len: Length of virtual or physical address range
 *
 * This structure must map 1:1 to the layout of struct iovec in user land
 * for a 64 bit OS to avoid additional conversions.
 */
struct coqoshv_iommu_range {
	__u64 start;
	__u64 len;
};
static_assert(sizeof(struct coqoshv_iommu_range) == 16, "");

/**
 * struct coqoshv_iommu_iova2va - support address translation
 * @num_rd: MUST be 0 on input
 * @num_wr: MUST be 0 on input
 * @device_va_base: not used
 * @input_range: input_range from IOMMU config, still available but deprecated
 * @iommu_status: IOMMU status flags
 * @range: Obsolete, MUST not be used by the device
 *
 * The ioctl() has been simplified without retiring it in a backwards compatible
 * manner. Recommended usage now is:
 *
 *   memset(&iova2va, 0, sizeof(struct coqoshv_iommu_iova2va);
 *   ret = ioctl(guest->fd, COQOSHV_IOMMU_IOVA2VA, &iova2va);
 *   Check ret to be 0
 *   Check COQOSHV_IOMMU_S_ATTACHED bit
 */
struct coqoshv_iommu_iova2va { /* Used by any device using the IOMMU feature */
	__u32 num_rd; /* IN */
	__u32 num_wr; /* IN */
	__u64 device_va_base; /* IN */
#define COQOSHV_IOMMU_S_ATTACHED 0x00000001
	__u32 iommu_status; /* OUT */
	__u32 reserved_1; /* OUT */
	struct coqoshv_iommu_range input_range; /* OUT */
	struct coqoshv_iommu_range range[1]; /* IN/OUT, not used */
};
static_assert(sizeof(struct coqoshv_iommu_iova2va) == 56, "");

/**
 * struct coqoshv_config - support virtio IOMMU CONFIG request
 * @page_size_mask: page_size_mask from config
 * @input_start: First driver virtual address (input_range.start from config)
 * @input_end: Last driver virtual address (input_range.endt from config)
 * @domain_start: First domain number (domain_range.start from config)
 * @domain_end: Last domain number (domain_range.end from config)
 */
struct coqoshv_iommu_config { /* Used by IOMMU device */
	__u64 page_size_mask; /* IN */
	__u64 input_start; /* IN */
	__u64 input_end; /* IN */
	__u32 domain_start; /* IN */
	__u32 domain_end; /* IN */
	__u32 reserved_1; /* IN. Reserved for probe_size */
	__u8 reserved_2; /* IN. Reserved for bypass (proposed. Not in spec) */
	__u8 reserved_3[3]; /* IN. As in proposed spec. */
};
static_assert(sizeof(struct coqoshv_iommu_config) == 40, "");

/**
 * struct coqoshv_id - provide information regarding version and supported features
 * @version: version in the form major.minor.patch
 * @features: common features supported by guest and device
*/
struct coqoshv_id { /* Used by Transport */
#define COQOSHV_F_UNIFIED_MEMORY_REGION (1ULL << 0)
	__u64 features; /* IN/OUT */
	__u8 version[COQOSHV_MAX_GUEST_VERSION]; /* OUT*/
	__u8 pad[8]; /* reserved for future use*/
};
static_assert(sizeof(struct coqoshv_id) == 56, "");

struct coqoshv_trace_stm_update {
	__u32 offset; /* OUT */
	__u32 size; /* OUT */
	__u32 slot; /* IN  */
};
static_assert(sizeof(struct coqoshv_trace_stm_update) == 12, "");

/* ioctl magic */
#define COQOSHVIO 0xC6

#define COQOSHV_BINDCHANNEL _IOW(COQOSHVIO, 0x32, struct coqoshv_channel)
#define COQOSHV_MEMREGION _IOWR(COQOSHVIO, 0x33, struct coqoshv_memregion)
#define COQOSHV_VIRTIOMMIOCAP _IOR(COQOSHVIO, 0x34, struct coqoshv_mmiocap)
#define COQOSHV_CREATEDMABUF _IOWR(COQOSHVIO, 0x35, struct coqoshv_dmabuf_data)
#define COQOSHV_ADDIOFD _IOW(COQOSHVIO, 0x36, struct coqoshv_io_fd)
#define COQOSHV_VIRTIOSHMEM _IOWR(COQOSHVIO, 0x37, struct coqoshv_shmem)
#define COQOSHV_MMIOFD _IOR(COQOSHVIO, 0x38, struct coqoshv_mmiofd)
#define COQOSHV_CV_KICKFD _IOR(COQOSHVIO, 0x39, struct coqoshv_cv_fd)
#define COQOSHV_CV_CALLFD _IOR(COQOSHVIO, 0x3A, struct coqoshv_cv_fd)

#define COQOSHV_IOMMU_ATTACH _IOW(COQOSHVIO, 0x3B, struct coqoshv_iommu_attach)
#define COQOSHV_IOMMU_DETACH _IOW(COQOSHVIO, 0x3C, struct coqoshv_iommu_attach)
#define COQOSHV_IOMMU_MAP _IOW(COQOSHVIO, 0x3D, struct coqoshv_iommu_map)
#define COQOSHV_IOMMU_UNMAP _IOW(COQOSHVIO, 0x3E, struct coqoshv_iommu_unmap)
#define COQOSHV_IOMMU_IOVA2VA \
	_IOWR(COQOSHVIO, 0x3F, struct coqoshv_iommu_iova2va)
#define COQOSHV_IOMMU_CONFIG _IOW(COQOSHVIO, 0x40, struct coqoshv_iommu_config)
#define COQOSHV_IOMMU_DEV_VA _IOW(COQOSHVIO, 0x41, struct coqoshv_iommu_range)
#define COQOSHV_ID _IOWR(COQOSHVIO, 0x42, struct coqoshv_id)
#define COQOSHV_IOMMU_RESET _IO(COQOSHVIO, 0x43)
#define COQOSHV_STM_UPDATE_CONFIG \
	_IOWR(COQOSHVIO, 0x44, struct coqoshv_trace_stm_update)

#define COQOSHV_IOC_MAXNR 0x44

/* Tag -1 is reserved for internal use. User should pick up MMIO tags on
 * per-use-case project basis
 */
#define COQOSHV_MMIO_TAG_GENERIC ((__u32)(-1))

#endif /* _UAPI__COQOSHV_H */
