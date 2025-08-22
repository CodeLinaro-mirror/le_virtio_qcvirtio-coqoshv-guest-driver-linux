/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#ifndef COQOS_MEM_PRIV_H
#define COQOS_MEM_PRIV_H

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <common/linux/interval_tree.h> /* must be first */

#include <common/coqos-mem.h>

#include <linux/mm.h>
#include <linux/mm_types.h>
#include <linux/slab.h>

#ifndef O_RDONLY
#define O_RDONLY 00000000
#endif

#ifndef O_WRONLY
#define O_WRONLY 00000001
#endif

#ifndef O_RDWR
#define O_RDWR 00000002
#endif

#ifndef O_CLOEXEC
#define O_CLOEXEC 02000000
#endif

/*
 * Special domain ID indicating that the endpoint is not attached to any IOMMU
 * domain.
 */
#define NO_DOMAIN ((unsigned int)-1)

/*
 * Special endpoint ID meaning "no endpoint" for filtering functions.
 */
#define NO_EP ((unsigned int)-1)

/**
 * struct coqos_iommu - I/O memory management unit.
 * @ep_list: List of IOMMU endpoints.
 * @ep_lock: Protects @ep_list.
 * @mm_task: Kernel thread to manage userspace memory.
 * @mm_queue: Command queue for memory management.
 * @umem: Unified memory region.
 * @umem_segments: Segments of the unified memory region.
 * @umem_nsegments: # of segments.
 *
 * All VIRTIO devices provided to the guest are under the supervision of IOMMU.
 * Therefore, it must be instantiated during module initialization.
 */
struct coqos_iommu {
	struct list_head ep_list;
	spinlock_t ep_lock;
	struct task_struct *mm_task;
	struct llist_head mm_queue;
	struct coqos_mem_region *umem;
	struct coqos_mem_region *umem_segments;
	unsigned int umem_nsegments;
};

/**
 * struct coqos_iommu_ep - IOMMU endpoint.
 * @list: Position in the list of endpoints.
 * @iommu: Parent vIOMMU instance.
 * @id: Endpoint ID (-1 = undefined).
 * @domain_id: Domain ID (-1 = undefined).
 * @root: Root of the IOVA->GPA translation tree.
 * @root_lock: Protects @root.
 * @vma_list: List of virtual memory areas.
 * @vma_lock: Protects @vma_list.
 * @dev: DMA-capable underlying device.
 * @refcnt: Reference counter.
 * @coqos_va_base: Start address of a contiguous virtual memory area set by
 *                 the COQOS VIRTIO device process.
 * @use_unified_region: Use the unified memory region.
 *
 * During initialization, the module must create an IOMMU endpoint for each
 * VIRTIO device provided to the virtual guest.
 *
 * We require that an IOMMU domain cannot contain more than one IOMMU endpoint.
 * Thus, endpoints and domains have a one-to-one mapping. In turn, this means
 * that the endpoint structure also describes the corresponding domain.
 *
 * By default, the endpoint is not attached to any domain, and the @domain_id
 * value is -1 (undefined).
 *
 * Once the virtual guest is provided with vIOMMU and the VIRTIO device is put
 * under its control, the corresponding @domain_id value is set via
 * VIRTIO_IOMMU_T_ATTACH/DETACH requests.
 */
struct coqos_iommu_ep {
	struct list_head list;
	struct coqos_iommu *iommu;
	unsigned int id;
	unsigned int domain_id;
	struct rb_root_cached root;
	rwlock_t root_lock;
	struct list_head vma_list;
	spinlock_t vma_lock;
	struct device *dev;
	unsigned int refcnt;
	unsigned long coqos_va_base;
	int use_unified_region : 1;
};

/**
 * struct coqos_iommu_range - Available range in the guest's address space.
 * @node: Node in the translation tree (= [ start IOVA, last IOVA ]).
 * @gpa_start: Start GPA of the range.
 * @access: Access rights (OR'ed VIRTIO_IOMMU_MAP_F_XXX values).
 *
 * Ranges are added and removed by the virtual guest via
 * VIRTIO_IOMMU_T_MAP/UNMAP requests, and are organized into the interval tree.
 */
struct coqos_iommu_range {
	struct interval_tree_node node;
	unsigned long gpa_start;
	unsigned int access;
};

/**
 * struct coqos_iommu_vma - Task's virtual memory area.
 * @list: Position in the list of VMAs.
 * @ep: Endpoint associated with the task.
 * @mm: Memory space to which the area belongs.
 * @vma: Kernel structure for the virtual memory area.
 * @refcnt: Reference counter.
 * @unmap_range: Called to unmap the specified IOVA range.
 * @release: Private callback for releasing @private_data.
 * @private_data: Private data associated with the area.
 *
 * The vIOMMU keeps track of all virtual memory areas mapped to user space using
 * a virtual memory area structures. These structures are used to update page
 * mappings based on updates to the translation tree.
 *
 * The task's virtual memory space for the corresponding memory areas is always
 * considered "remote" relative to the kernel part of the vIOMMU device, meaning
 * we must switch to the appropriate @mm before any page table update.
 *
 * @vma may become NULL. This means that the corresponding area has been removed
 * (unmapped from the process in user space), and all that is required is to
 * release the corresponding module structure.
 */
struct coqos_iommu_vma {
	struct list_head list;
	struct coqos_iommu_ep *ep;
	struct mm_struct *mm;
	struct vm_area_struct *vma;
	unsigned int refcnt;
	void (*unmap_range)(struct coqos_iommu_vma *cvma, unsigned long iova,
			    unsigned long size);
	void (*release)(struct coqos_iommu_vma *cvma);
	void *private_data;
};

/**
 * coqos_mem_open() - Common vma->vm_ops->open() function.
 * @vma: Virtual memory area.
 *
 * Context: Process context. Takes and releases the ep->vma_lock.
 */
void coqos_mem_open(struct vm_area_struct *vma);

/**
 * coqos_mem_close() - Common vma->vm_ops->close() function.
 * @vma: Virtual memory area.
 *
 * Context: Process context. Takes and releases the ep->vma_lock.
 */
void coqos_mem_close(struct vm_area_struct *vma);

/**
 * coqos_mem_data - Private data of the memory file descriptor.
 * @region: Memory region exported to user space.
 * @ep: Endpoint accessing the memory region.
 */
struct coqos_mem_data {
	struct coqos_mem_region *region;
	struct coqos_iommu_ep *ep;
};

static inline struct coqos_mem_data *
coqos_mem_data_alloc(struct coqos_mem_region *region, struct coqos_iommu_ep *ep)
{
	struct coqos_mem_data *data;

	data = kzalloc(sizeof(*data), GFP_KERNEL);
	if (data) {
		data->region = region;
		data->ep = ep;
	}

	return data;
}

extern const struct file_operations coqos_mem_file_ops;

struct coqoshv_dmabuf_data;
struct coqoshv_mem_data;
struct coqos_mem_dma_buf;

/**
 * coqos_mem_dma_create() - Create a DMABUF object.
 * @ep: Endpoint that owns the object.
 * @data: DMABUF object creation options.
 * @sgs: Memory region segments.
 * @nsgs: Number of segments.
 *
 * Context: Any context that permits to sleep.
 * Return: Object on success, ERR_PTR(-errno) on failure.
 */
struct coqos_mem_dma_buf *coqos_mem_dma_create(struct coqos_iommu_ep *ep,
					       struct coqoshv_dmabuf_data *data,
					       struct coqoshv_mem_data *sgs,
					       unsigned int nsgs);

/**
 * coqos_mem_dma_destroy() - Destroy the existing DMABUF object.
 * @cdmabuf: DMABUF object.
 *
 * Context: Any context.
 */
void coqos_mem_dma_destroy(struct coqos_mem_dma_buf *cdmabuf);

/**
 * enum coqos_iommu_cmd_type - Types of memory management commands.
 * @COQOS_IOMMU_CMD_SET_DOMAIN: Attach the endpoint to the specified domain.
 * @COQOS_IOMMU_CMD_UNMAP_RANGE: Unmap the specified IOVA range.
 */
enum coqos_iommu_cmd_type {
	COQOS_IOMMU_CMD_SET_DOMAIN,
	COQOS_IOMMU_CMD_UNMAP_RANGE,
};

/**
 * struct coqos_iommu_cmd - Memory management command.
 * @node: Position in the command queue.
 * @ep: Target endpoint.
 * @type: Command type.
 * @domain_id: Domain ID (SET_DOMAIN).
 * @iova_start: Start IOVA of the range (UNMAP_RANGE).
 * @iova_end: End IOVA of the range (UNMAP_RANGE).
 * @notify: Command completion notification.
 * @rc: Command return code (0 on success, -errno on failure).
 */
struct coqos_iommu_cmd {
	struct llist_node node;
	struct coqos_iommu_ep *ep;
	enum coqos_iommu_cmd_type type;
	unsigned int domain_id;
	unsigned long iova_start;
	unsigned long iova_end;
	struct completion notify;
	int rc;
};

static inline void coqos_iommu_zap_vma_ptes(struct vm_area_struct *vma,
					    unsigned long va,
					    unsigned long size)
{
	unsigned long vm_flags = vma->vm_flags;

	/* Temporarily enforce PFNMAP since zap_vma_ptes() requires it */
	vma->vm_flags |= VM_PFNMAP;
	zap_vma_ptes(vma, va, size);
	vma->vm_flags = vm_flags;
}

static inline int
coqos_iommu_range_refine(unsigned long a_start, unsigned long a_end,
			 unsigned long b_start, unsigned long b_end,
			 unsigned long *c_start, unsigned long *c_end)
{
	if (b_start > a_end || a_start > b_end)
		return -1;

	*c_start = max(a_start, b_start);
	*c_end = min(a_end, b_end);

	return 0;
}

int coqos_mem_init(void);

void coqos_mem_exit(void);

#endif /* COQOS_MEM_PRIV_H */
