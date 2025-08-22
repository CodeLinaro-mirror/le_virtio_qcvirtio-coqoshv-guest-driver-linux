/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#ifndef COQOS_MEM_H
#define COQOS_MEM_H

struct coqos_iommu;
struct coqos_iommu_ep;
struct device;
struct vm_area_struct;

/**
 * enum coqos_vm_flags - Virtual memory area flags.
 * @COQOS_VM_F_IO: I/O memory area.
 * @COQOS_VM_F_MEM: System memory area.
 * @COQOS_VM_F_NC: Non-cached memory area.
 * @COQOS_VM_F_WB: Write-combine memory area.
 * @COQOS_VM_F_WT: Write-through memory area.
 *
 * These flags specify additional information about the memory area and are used
 * in the common coqos_mem_file_mmap() operation, which maps to user space all
 * the regions described by the struct coqos_mem_region.
 *
 * These regions can be:
 *
 *   1) virtual guest memory regions,
 *   2) I/O memory regions,
 *   3) memory regions allocated on the host side.
 *
 * 1) is the default case, and the module must specify the appropriate flag to
 * indicate case 2) or 3).
 *
 * In all three cases, the module can also specify the required memory caching
 * attribute, if needed.
 */
enum coqos_vm_flags {
	COQOS_VM_F_IO = (1 << 0),
	COQOS_VM_F_MEM = (1 << 1),
	COQOS_VM_F_NC = (1 << 2),
	COQOS_VM_F_WB = (1 << 3),
	COQOS_VM_F_WT = (1 << 4),
};

/**
 * struct coqos_mem_fd - Memory region file descriptor.
 * @file: [out] Created file descriptor.
 * @fd: [out] File descriptor number assigned to @file.
 * @flags: [in] Specifies values from "fcntl.h" (e.g. O_CLOEXEC, etc).
 */
struct coqos_mem_fd {
	struct file *file;
	int fd;
	unsigned int flags;
};

/**
 * struct coqos_mem_region - Memory region accessible from user space.
 * @address: Region start address (IPA or GPA).
 * @size: Region size.
 * @va_offset: Offset from the start VA in user space.
 * @page_size: Page size in the region.
 * @vm_flags: Flags for the virtual memory area (OR'ed COQOS_VM_F_XXX values).
 * @create_fd: Create a file descriptor for the region.
 * @close_fd: Close a file descriptor for the region.
 *
 * As in the case of a hardware MMU, a hardware IOMMU has two stages of address
 * translation:
 *
 *   ------> [ Stage 1 ] -----> [ Stage 2 ] ---->
 *    IOVA                IPA                PA
 *
 * But in the case of vIOMMU running inside a virtual machine, the resulting PAs
 * are still IPAs, but from a different address space. Therefore, to distinguish
 * different kinds of intermediate physical addresses, the following notation is
 * used:
 *
 *   1) IPA = addresses on the side of the VIRTIO DEVICE
 *
 *   2) GPA = addresses on the side of the VIRTIO DRIVER
 *            (guest physical addresses)
 *
 * Thus, placing vIOMMU in a virtual machine creates an additional stage of
 * translation, splitting stage 1 into two:
 *
 *           +---[ vIOMMU ]-----------------------+
 *           |                                    |
 *   ------> | [ Stage 1.1 ] -----> [ Stage 1.2 ] | -----> [ Stage 2 ] ---->
 *    IOVA   |                GPA                 |  IPA                PA
 *           |                                    |
 *   ------> | ---------------------------------- | ----------------------->
 *    IOVA   |     bypass mode (IOVA = PA)        |                     PA
 *           +------------------------------------+
 *
 * IOVAs here are also known as bus/device/DMA addresses, and are analogous to
 * virtual addresses translated by MMU, but used by devices for memory access.
 *
 * The underlying memory region must meet the following conditions:
 *
 *   a) GPA = IPA
 *
 *   b) Continuous in the IPA space
 *
 * These conditions can always be guaranteed by appropriate tuning of the
 * stage 2 translation.
 *
 * For each of the available memory regions, the module must specify a pair of
 * functions @create_fd and @close_fd. These can be functions provided by the
 * common part, or custom implementations from the module.
 *
 * The @create_fd returns 0 on success, -errno on failure.
 *
 * Since file descriptors are meant to be exported to user space, they are
 * created when the corresponding requests from user space are processed. Such
 * a request may fail after the file descriptor has already been created
 * (e.g. copy_to_user() failed). In this case, the file descriptor must be
 * closed, and @close_fd is used to release all allocated resources (private
 * data for the file, etc.)
 */
struct coqos_mem_region {
	unsigned long address;
	unsigned long size;
	unsigned long va_offset;
	unsigned int page_size;
	unsigned int vm_flags;
	int (*create_fd)(struct coqos_mem_region *region,
			 struct coqos_iommu_ep *ep, struct coqos_mem_fd *fd);
	void (*close_fd)(struct coqos_mem_region *region,
			 struct coqos_mem_fd *fd);
};

/**
 * coqos_mem_file_region_mmap() - Map the guest region to user space.
 * @ep: Endpoint accessing the memory region.
 * @region: Underlying memory region.
 * @vma: Task's virtual memory area.
 *
 * Context: Process context.
 * Return: 0 on success, -errno on failure.
 */
int coqos_mem_file_region_mmap(struct coqos_iommu_ep *ep,
			       struct coqos_mem_region *region,
			       struct vm_area_struct *vma);

/**
 * coqos_mem_create_fd() - Create a file descriptor for the non-anonymous inode.
 * @region: Underlying memory region.
 * @ep: Endpoint accessing the memory region.
 * @fd: File descriptor.
 *
 * The @region and @ep must not be NULL.
 *
 * This function is intended to be assigned to the @create_fd field in the
 * memory region structure.
 *
 * Context: Any context that permits to sleep.
 * Return: 0 on success, -errno on failure.
 */
int coqos_mem_create_fd(struct coqos_mem_region *region,
			struct coqos_iommu_ep *ep, struct coqos_mem_fd *fd);

/**
 * coqos_mem_close_fd() - Close a file descriptor.
 * @region: Underlying memory region.
 * @fd: File descriptor.
 *
 * This function is intended to be assigned to the @close_fd field in the memory
 * region structure.
 *
 * Context: Any context that permits to sleep.
 */
void coqos_mem_close_fd(struct coqos_mem_region *region,
			struct coqos_mem_fd *fd);

/**
 * coqos_mem_anon_create_fd() - Create a file descriptor for the anonymous
 *                              inode.
 * @region: Underlying memory region.
 * @ep: Unused.
 * @fd: File descriptor.
 *
 * The @region must not be NULL.
 *
 * This function is intended to be assigned to the @create_fd field in the
 * memory region structure.
 *
 * Context: Any context that permits to sleep.
 * Return: 0 on success, -errno on failure.
 */
int coqos_mem_anon_create_fd(struct coqos_mem_region *region,
			     struct coqos_iommu_ep *ep,
			     struct coqos_mem_fd *fd);

/**
 * coqos_mem_anon_alloc() - Allocate a physical memory region and use anonymous
 *                          inodes to create file descriptors.
 * @size: Memory region size.
 *
 * The @size value is aligned to the PAGE_SIZE internally.
 *
 * The function is used in VIRTIO PCI to create a shared memory for COQOS VIRTIO
 * rings.
 *
 * Context: Any context that permits to sleep.
 * Return: Memory region on success, NULL on failure.
 */
struct coqos_mem_region *coqos_mem_anon_alloc(unsigned long size);

void coqos_mem_anon_free(struct coqos_mem_region *region);

void *coqos_mem_anon_area(struct coqos_mem_region *region);

/**
 * coqos_iommu_create() - Create an instance of vIOMMU.
 *
 * Context: Any context that permits to sleep.
 * Return: Instance on success, NULL on failure.
 */
struct coqos_iommu *coqos_iommu_create(void);

/**
 * coqos_iommu_destroy() - Destroy an instance of vIOMMU.
 * @iommu: vIOMMU instance.
 *
 * Context: Any context.
 */
void coqos_iommu_destroy(struct coqos_iommu *iommu);

/**
 * coqos_iommu_ep_create() - Create IOMMU endpoint.
 * @iommu: vIOMMU instance.
 * @dev: DMA-capable underlying device.
 *
 * Context: Any context that permits to sleep.
 *          Takes and releases the iommu->ep_lock.
 * Return: Endpoint on success, ERR_PTR(-errno) on failure.
 */
struct coqos_iommu_ep *coqos_iommu_ep_create(struct coqos_iommu *iommu,
					     struct device *dev);

/**
 * coqos_iommu_ep_get() - Pin the endpoint associated with @ep.
 * @ep: IOMMU endpoint.
 *
 * Context: Any context. Takes and releases the iommu->ep_lock.
 * Return: @ep.
 */
struct coqos_iommu_ep *coqos_iommu_ep_get(struct coqos_iommu_ep *ep);

/**
 * coqos_iommu_ep_put() - Release the reference acquired by create/get().
 * @ep: IOMMU endpoint.
 *
 * @ep can be NULL.
 *
 * Context: Any context. Takes and releases the iommu->ep_lock.
 */
void coqos_iommu_ep_put(struct coqos_iommu_ep *ep);

/**
 * coqos_iommu_ep_set_id() - Set endpoint ID.
 * @ep: IOMMU endpoint.
 * @id: Endpoint ID (-1 = undefined).
 *
 * Context: Any context. Takes and releases the iommu->ep_lock.
 */
void coqos_iommu_ep_set_id(struct coqos_iommu_ep *ep, unsigned int id);

/**
 * coqos_mem_ioctl() - Handle IOCTL request.
 * @iommu: vIOMMU instance.
 * @ep: IOMMU endpoint.
 * @regions: Memory regions visible to the endpoint.
 * @nregions: Number of regions.
 * @cmd: IOCTL request code.
 * @arg: IOCTL request argument.
 *
 * The module must use this function to process all IOCTL requests related to
 * memory regions or vIOMMU.
 *
 * Context: Process context.
 * Return: 0 on success, -errno on failure.
 */
long coqos_mem_ioctl(struct coqos_iommu *iommu, struct coqos_iommu_ep *ep,
		     struct coqos_mem_region *regions, unsigned int nregions,
		     unsigned int cmd, unsigned long arg);

/**
 * coqos_iommu_set_unified_region() - Setup the unified memory region.
 * @iommu: vIOMMU instance.
 * @regions: Memory regions visible to endpoints.
 * @nregions: # of regions.
 *
 * Context: Any context.
 * Return: 0 on success, -errno on failure.
 */
int coqos_iommu_set_unified_region(struct coqos_iommu *iommu,
				   struct coqos_mem_region *regions,
				   unsigned int nregions);

/**
 * coqos_iommu_ep_use_unified_region() - Enable the unified memory region for
 *                                       the endpoint.
 * @ep: IOMMU endpoint.
 *
 * Context: Any context.
 */
void coqos_iommu_ep_use_unified_region(struct coqos_iommu_ep *ep);

#endif /* COQOS_MEM_H */
