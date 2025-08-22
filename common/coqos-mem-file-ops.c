/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include "coqos-mem-priv.h"

#include <linux/file.h>
#include <linux/fs.h>
#include <linux/pfn_t.h>

#if KERNEL_VERSION(4, 16, 0) > LINUX_VERSION_CODE
typedef int vm_fault_t;

static inline vm_fault_t vmf_insert_page(struct vm_area_struct *vma,
					 unsigned long addr, struct page *page)
{
	int rc = vm_insert_page(vma, addr, page);

	if (unlikely(rc < 0 && rc != -EBUSY)) {
		if (rc == -ENOMEM)
			return VM_FAULT_OOM;
		return VM_FAULT_SIGBUS;
	}

	return VM_FAULT_NOPAGE;
}

static inline vm_fault_t vmf_insert_mixed(struct vm_area_struct *vma,
					  unsigned long addr, pfn_t pfn)
{
	int rc = vm_insert_mixed(vma, addr, pfn);

	if (unlikely(rc < 0 && rc != -EBUSY)) {
		if (rc == -ENOMEM)
			return VM_FAULT_OOM;
		return VM_FAULT_SIGBUS;
	}

	return VM_FAULT_NOPAGE;
}
#endif

/*
 * Address Translation
 * ===================
 *
 * As explained in the comment for memory regions in the
 * "include/common/coqos-mem.h" file, address translation involves two stages.
 * The following is a description of how these stages could be implemented using
 * the approach used in many modern VMMs:
 *
 *   1) Stage 1.1: IOVA->GPA [user space]
 *
 *      In requests from the VIRTIO driver, the device receives IOVAs instead of
 *      standard GPAs, as in the case without vIOMMU.
 *
 *      Thus, before any access to guest memory pages, the device must first
 *      find out the correct GPA for those pages. In turn, this requires the
 *      presence and use of a IOVA->GPA translation tree that is updated by
 *      the vIOMMU device upon requests from the guest.
 *
 *      Since all the guest regions are mapped into the virtual memory of the
 *      device process, then the device finds the virtual memory region
 *      corresponding to the resulting GPA, and calculates the target VA.
 *
 *      The last step is to access the virtual memory at the resulting VA.
 *
 *      The important point here is that the device process asks the kernel to
 *      map the memory page using the specified GPA. Thus, in order to find out
 *      the target GPA from the specified IOVA, we need a translation tree for
 *      the user space.
 *
 *   2) Stage 1.2: GPA->IPA [kernel space]
 *
 *      When the process's virtual memory is accessed, the page fault handler is
 *      triggered.
 *
 *      Since the offset of the accessed VA from the start of the current VMA
 *      corresponds to the offset of the target GPA from the start of the
 *      corresponding guest region, the target GPA can be easily calculated.
 *
 *      Then, if necessary, the kernel module performs the necessary
 *      calculations to get the target IPA from the specified GPA.
 *
 *      Then sets the correct memory page for the specified VA.
 *
 * When working under the management of vIOMMU, COQOS VIRTIO devices use a
 * special optimized address translation scheme, which avoids the use of a
 * translation tree in user space:
 *
 * In user space:
 *
 *   1) All available guest memory regions are mapped into one continuous
 *      virtual memory area (the order of the guest regions is not important).
 *
 *      VMA_BASE (start address)
 *         v
 *         |<---------- continuous VA range ----------->|
 *         +------------+------------+     +------------+
 *         |  region 1  |  region 2  | ... |  region N  |
 *         +------------+------------+     +------------+
 *         ^                                            ^
 * offset: 0 ....................................... VMA_SIZE = total length
 *
 *   2) The COQOS VIRTIO IOMMU device configures the virtual guest so that it
 *      can only use IOVAs in the [0 ... VMA_SIZE-1] range for VIRTIO devices.
 *
 *      This means that any IOVA received by the VIRTIO device in a request from
 *      the driver is an offset from the beginning of the continuous virtual
 *      memory area.
 *
 *      And this allows us to change the approach to mapping memory pages to
 *      user space. Now the device process can ask the kernel to map memory
 *      pages not by the specified GPA, but directly by the specified IOVA.
 *      Hence, we no longer need a translation tree in user space.
 *
 *      For this...
 *
 *   3) During startup, the VIRTIO device reports its VMA_BASE value to the
 *      kernel module (the `coqos_va_base` field below).
 *
 *   4) When accessing the guest memory, instead of performing the IOVA->GPA->VA
 *      translation sequence described above, the device calculates the target
 *      VA using the following simple formula
 *
 *        VA = VMA_BASE + IOVA
 *
 *      and accesses the virtual memory at this address.
 *
 * In kernel space:
 *
 *   1) In the page fault handler, the module calculates the target IOVA using
 *      the inverse formula:
 *
 *        IOVA = VA - VMA_BASE
 *
 *   2) The actual IOVA->GPA translation tree is maintained by the kernel module
 *      itself, and is used to calculate the target GPA.
 *
 *   3) Then, if necessary, the kernel module performs the necessary
 *      calculations to get the target IPA from the specified GPA.
 *
 *   4) Then sets the correct memory page for the specified VA.
 *
 * PS: The current implementation only supports the case of 1:1 mapping between
 *     GPAs and IPAs, so there are no extra steps to calculate IPAs. But if
 *     necessary, this functionality can easily be added.
 */
static int coqos_mem_iommu_fault(struct coqos_iommu_ep *ep,
				 struct vm_area_struct *vma,
				 struct vm_fault *vmf, unsigned long *pfn)
{
	unsigned long iova;
	struct interval_tree_node *node;
	struct coqos_iommu_range *range;
	unsigned long gpa = 0;
	unsigned int access = 0;

#if KERNEL_VERSION(5, 16, 0) <= LINUX_VERSION_CODE
	if (unlikely(vmf->flags & FAULT_FLAG_INSTRUCTION))
		return -1;
#endif

	iova = PFN_PHYS(vmf->pgoff);
	if (!ep->use_unified_region)
		iova += vma->vm_start - ep->coqos_va_base;

	read_lock(&ep->root_lock);
	node = interval_tree_iter_first(&ep->root, iova, iova + PAGE_SIZE - 1);
	if (likely(node)) {
		range = container_of(node, struct coqos_iommu_range, node);
		gpa = range->gpa_start + (iova - node->start);
		access = range->access;
	}
	read_unlock(&ep->root_lock);

	/*
	 * Ideally, the next if-block should look like this:
	 *
	 *   if (vmf->flags & FAULT_FLAG_WRITE) {
	 *       if (!(access & VIRTIO_IOMMU_MAP_F_WRITE))
	 *           return -1;
	 *   } else if (!(access & VIRTIO_IOMMU_MAP_F_READ)) {
	 *       return -1;
	 *   }
	 *
	 * But this is impossible in practice due to ambiguity in the DMABUF
	 * subsystem.
	 *
	 * First, the underlying memory of a DMABUF object can be accessed in
	 * two ways:
	 *
	 *   a) Via mapped guest memory regions (this control path),
	 *
	 *   b) Via mapped DMABUF object.
	 *
	 * And there is no way to distinguish access to vring descriptors (= no
	 * issues with checking access rights) and to DMA buffers (= issues with
	 * checking access rights). Thus, everything needs to be handled the
	 * same way.
	 *
	 * Second, mappings for DMABUF objects are created when the driver is
	 * about to send the buffer to the underlying device. Access rights for
	 * pages containing a buffer are set depending on the DMA-direction as
	 * follows:
	 *
	 *   a) DMA_BIDIRECTIONAL = R/W
	 *
	 *   b) DMA_TO_DEVICE = R/O
	 *
	 *   c) DMA_FROM_DEVICE = W/O
	 *
	 * If the driver uses different values for the DMA-direction, then
	 * different mappings are created for each of these. This means that
	 * different DMA-directions use different IOVA addresses for the same
	 * DMABUF object.
	 *
	 * The problem is that the protocol for VIRTIO devices using DMA buffers
	 * implies only a single sending of buffer addresses to the device side.
	 * For example the RESOURCE_ATTACH_BACKING request for the VIRTIO GPU
	 * device.
	 *
	 * This means that the same IOVA set will be used for different accesses
	 * to the buffer during the lifetime of the DMABUF object. And depending
	 * on the circumstances, arbitrarily, this may be the IOVAs for a), b)
	 * or c) mapping from above.
	 *
	 * Third, both the device side and the driver side always imply
	 * (and use) a buffer in R/W mode, so the buffer is always mapped to
	 * user space with R/W permissions.
	 *
	 * As a result, it becomes a typical situation when a user space process
	 * receives SIGBUS due to an attempt to write to R/O memory, or when
	 * trying to read from W/O memory.
	 *
	 * And the only thing we can do here is check that the page (at least)
	 * is available somehow for the process.
	 */
	if (unlikely(!access))
		return -1;

	*pfn = PHYS_PFN(gpa);

	return 0;
}

static int coqos_mem_umem_fault(struct coqos_iommu_ep *ep,
				struct vm_area_struct *vma,
				struct vm_fault *vmf, unsigned long *pfn)
{
	unsigned long gpa = ep->iommu->umem->address + PFN_PHYS(vma->vm_pgoff) +
			    PFN_PHYS(vmf->pgoff);
	struct coqos_mem_region *segments = ep->iommu->umem_segments;
	unsigned int nsegments = ep->iommu->umem_nsegments;
	unsigned int i;

	for (i = 0; i < nsegments; i++) {
		unsigned long start = segments[i].address;
		unsigned long end = start + segments[i].size;

		if (start <= gpa && gpa < end) {
			*pfn = PHYS_PFN(gpa);
			return 0;
		}
	}

	return -1;
}

#if KERNEL_VERSION(4, 10, 0) > LINUX_VERSION_CODE
static vm_fault_t coqos_mem_fault(struct vm_area_struct *vma,
				  struct vm_fault *vmf)
{
#else
static vm_fault_t coqos_mem_fault(struct vm_fault *vmf)
{
	struct vm_area_struct *vma = vmf->vma;
#endif
	struct coqos_iommu_vma *cvma = vma->vm_private_data;
	struct coqos_iommu_ep *ep = cvma->ep;
	unsigned long va = vma->vm_start + PFN_PHYS(vmf->pgoff);
	unsigned long pfn;

	if (ep->domain_id != NO_DOMAIN) {
		if (coqos_mem_iommu_fault(ep, vma, vmf, &pfn))
			goto on_sigbus;

	} else if (ep->use_unified_region) {
		if (coqos_mem_umem_fault(ep, vma, vmf, &pfn))
			goto on_sigbus;
	} else {
		struct coqos_mem_region *region = cvma->private_data;
		unsigned long gpa = region->address + PFN_PHYS(vma->vm_pgoff) +
				    PFN_PHYS(vmf->pgoff);

		pfn = PHYS_PFN(gpa);
	}

	if (pfn_valid(pfn))
		return vmf_insert_page(vma, va, pfn_to_page(pfn));
	else
		return vmf_insert_mixed(vma, va, pfn_to_pfn_t(pfn));

on_sigbus:
	pr_err("iommu(%08x): access violation\n", ep->id);

	return VM_FAULT_SIGBUS;
}

static const struct vm_operations_struct coqos_mem_ops = {
	.open = coqos_mem_open,
	.close = coqos_mem_close,
	.fault = coqos_mem_fault,
};

static void coqos_mem_file_unmap_range(struct coqos_iommu_vma *cvma,
				       unsigned long iova, unsigned long size)
{
	struct vm_area_struct *vma = cvma->vma;
	unsigned long vma_iova = 0;
	unsigned long vma_size = vma->vm_end - vma->vm_start;
	unsigned long start;
	unsigned long end;

	if (!cvma->ep->use_unified_region)
		vma_iova = vma->vm_start - cvma->ep->coqos_va_base;

	if (coqos_iommu_range_refine(iova, iova + size, vma_iova,
				     vma_iova + vma_size, &start, &end))
		return;

	coqos_iommu_zap_vma_ptes(vma, vma->vm_start + (start - vma_iova),
				 end - start);
}

int coqos_mem_file_region_mmap(struct coqos_iommu_ep *ep,
			       struct coqos_mem_region *region,
			       struct vm_area_struct *vma)
{
	struct coqos_iommu_vma *cvma;
	unsigned long offset = vma->vm_pgoff << PAGE_SHIFT;
	unsigned long size = vma->vm_end - vma->vm_start;

	if (!ep || !region || offset + size > region->size)
		return -EINVAL;

	cvma = kzalloc(sizeof(*cvma), GFP_KERNEL);
	if (!cvma)
		return -ENOMEM;

	INIT_LIST_HEAD(&cvma->list);
	cvma->ep = ep;
	cvma->mm = vma->vm_mm;
	cvma->vma = vma;
	cvma->refcnt = 1;
	cvma->unmap_range = coqos_mem_file_unmap_range;
	cvma->private_data = region;

	vma->vm_flags |= VM_MIXEDMAP | VM_DONTEXPAND | VM_DONTDUMP;
	vma->vm_ops = &coqos_mem_ops;
	vma->vm_private_data = cvma;

	/* Symmetrical to coqos_mem_close() */
	coqos_iommu_ep_get(ep);

	spin_lock(&ep->vma_lock);
	list_add_tail(&cvma->list, &ep->vma_list);
	spin_unlock(&ep->vma_lock);

	return 0;
}

static loff_t coqos_mem_file_llseek(struct file *file, loff_t offset,
				    int whence)
{
	struct coqos_mem_data *data = file->private_data;
	struct coqos_mem_region *region = data->region;

	if (!region)
		return -EINVAL;

	return fixed_size_llseek(file, offset, whence, region->size);
}

static int coqos_mem_file_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct coqos_mem_data *data = file->private_data;
	struct coqos_mem_region *region = data->region;

	if (!region)
		return -EINVAL;

	if (region->vm_flags & COQOS_VM_F_NC)
		vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);
	if (region->vm_flags & COQOS_VM_F_WB)
		vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
	if (region->vm_flags & COQOS_VM_F_WT)
		vma->vm_page_prot = pgprot_writethrough(vma->vm_page_prot);

	if (region->vm_flags & COQOS_VM_F_IO)
		return vm_iomap_memory(vma, region->address,
				       vma->vm_end - vma->vm_start);

	if (region->vm_flags & COQOS_VM_F_MEM)
		return remap_pfn_range(vma, vma->vm_start,
				       PHYS_PFN(region->address),
				       vma->vm_end - vma->vm_start,
				       vma->vm_page_prot);

	return coqos_mem_file_region_mmap(data->ep, region, vma);
}

static int coqos_mem_file_release(struct inode *inode, struct file *file)
{
	struct coqos_mem_data *data = file->private_data;

	/* Symmetrical to create_fd() */
	coqos_iommu_ep_put(data->ep);

	kfree(data);

	return 0;
}

const struct file_operations coqos_mem_file_ops = {
	.owner = THIS_MODULE,
	.llseek = coqos_mem_file_llseek,
	.mmap = coqos_mem_file_mmap,
	.release = coqos_mem_file_release,
};
