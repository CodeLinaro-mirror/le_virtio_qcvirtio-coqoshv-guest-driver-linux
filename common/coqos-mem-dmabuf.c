/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include "coqos-mem-priv.h"

#include <linux/dma-buf.h>
#include <linux/module.h>
#include <linux/version.h>
#include <linux/vmalloc.h>

#include <uapi/linux/coqoshv.h>

#if defined(__has_include) && __has_include(<uapi/linux/ion.h>)
#include <uapi/linux/ion.h>
#endif

/*
 * DMA_ATTR_FORCE_COHERENT attribute available on Qualcomm MSM kernels only,
 * so define it in case generic kernels
 */
#if !defined(DMA_ATTR_FORCE_COHERENT)
#define DMA_ATTR_FORCE_COHERENT 0u
#endif

/**
 * struct coqos_mem_sg - Scatter/gather element describing a single continuous
 *                       segment of the region.
 * @iova: IOVA of the segment.
 * @gpa: GPA of the segment.
 * @size: Segment size in bytes.
 */
struct coqos_mem_sg {
	unsigned long iova;
	unsigned long gpa;
	unsigned long size;
};

/**
 * struct coqos_mem_sg_table - Scatter/gather table describing the region.
 * @kref: Reference counter.
 * @nsgs: Number of the SG elements.
 * @sgs: SG elements.
 *
 * The table is shared between the DMABUF object and the created VMAs, thus
 * @kref is used to control the lifetime of the allocated structure.
 *
 * It's used to create kernel SG tables for the target device, map the region to
 * user space, and unmap existing VMAs.
 */
struct coqos_mem_sg_table {
	struct kref kref;
	unsigned int nsgs;
	struct coqos_mem_sg sgs[];
};

static struct coqos_mem_sg_table *coqos_mem_sg_table_alloc(unsigned int nsgs)
{
	struct coqos_mem_sg_table *sgt;

	sgt = kzalloc(sizeof(*sgt) + sizeof(*sgt->sgs) * nsgs, GFP_KERNEL);
	if (!sgt)
		return NULL;

	kref_init(&sgt->kref);
	sgt->nsgs = nsgs;

	return sgt;
}

static void *coqos_mem_sg_table_vmap(struct coqos_mem_sg_table *csgt,
				     size_t size)
{
	struct page **pages;
	void *va;
	unsigned int n;
	unsigned int i, j;

	n = size / PAGE_SIZE;

	pages = kcalloc(n, sizeof(*pages), GFP_KERNEL);
	if (!pages)
		return ERR_PTR(-ENOMEM);

	for (i = 0, j = 0; i < csgt->nsgs; i++) {
		unsigned long gpa = csgt->sgs[i].gpa;
		unsigned long size = csgt->sgs[i].size;
		unsigned long pa;

		for (pa = gpa; pa < gpa + size; pa += PAGE_SIZE)
			pages[j++] = pfn_to_page(PFN_DOWN(pa));
	}

	va = vmap(pages, n, VM_MAP, PAGE_KERNEL);
	kfree(pages);
	return va ? va : ERR_PTR(-EINVAL);
}

static void coqos_mem_sg_table_free(struct kref *kref)
{
	struct coqos_mem_sg_table *sgt =
		container_of(kref, struct coqos_mem_sg_table, kref);

	kfree(sgt);
}

static inline void coqos_mem_sg_table_get(struct coqos_mem_sg_table *sgt)
{
	kref_get(&sgt->kref);
}

static inline void coqos_mem_sg_table_put(struct coqos_mem_sg_table *sgt)
{
	if (sgt)
		kref_put(&sgt->kref, coqos_mem_sg_table_free);
}

/**
 * struct coqos_mem_dma_buf - DMABUF object representation.
 * @ep: Endpoint that owns the object.
 * @sgt: Scatter/gather table.
 * @size: Region size in bytes.
 * @dmabuf: DMABUF object.
 * @mutex: Synchronizes the DMABUF map/unmap operations of the object.
 * @attrs: Attributes for the DMABUF map/unmap operations of the object.
 * @va: Virtual address for the DMABUF vmap/vunmap operations of the object.
 */
struct coqos_mem_dma_buf {
	struct coqos_iommu_ep *ep;
	struct coqos_mem_sg_table *sgt;
	unsigned long size;
	struct dma_buf *dmabuf;
	struct mutex mutex;
	unsigned long attrs;
#ifdef ION_FLAG_CACHED
	unsigned long flags;
#endif
	void *va;
};

static struct sg_table *coqos_mem_dma_buf_map(struct dma_buf_attachment *attach,
					      enum dma_data_direction dir)
{
	struct coqos_mem_dma_buf *cdmabuf = attach->priv;
	struct coqos_mem_sg_table *csgt = cdmabuf->sgt;
	struct sg_table *sgt;
	struct scatterlist *sg;
	unsigned int i;
	int n;
	int rc;
#if KERNEL_VERSION(4, 8, 0) > LINUX_VERSION_CODE
	DEFINE_DMA_ATTRS(attrs);
#endif

	sgt = kzalloc(sizeof(*sgt), GFP_KERNEL);
	if (!sgt)
		return ERR_PTR(-ENOMEM);

	if (sg_alloc_table(sgt, csgt->nsgs, GFP_KERNEL)) {
		kfree(sgt);
		return ERR_PTR(-ENOMEM);
	}

	for_each_sg(sgt->sgl, sg, sgt->nents, i)
		sg_set_page(sg, pfn_to_page(PHYS_PFN(csgt->sgs[i].gpa)),
			    csgt->sgs[i].size, 0);

	if (mutex_lock_interruptible(&cdmabuf->mutex)) {
		rc = -EINTR;
		goto on_failure;
	}
#if KERNEL_VERSION(4, 8, 0) > LINUX_VERSION_CODE
	dma_set_attr(cdmabuf->attrs, &attrs);
	n = dma_map_sg_attrs(attach->dev, sgt->sgl, sgt->nents, dir, &attrs);
#else
	n = dma_map_sg_attrs(attach->dev, sgt->sgl, sgt->nents, dir,
			     cdmabuf->attrs);
#endif
	mutex_unlock(&cdmabuf->mutex);

	if (!n) {
		rc = -EIO;
		goto on_failure;
	}

	return sgt;

on_failure:
	sg_free_table(sgt);
	kfree(sgt);

	return ERR_PTR(rc);
}

static void coqos_mem_dma_buf_unmap(struct dma_buf_attachment *attach,
				    struct sg_table *sgt,
				    enum dma_data_direction dir)
{
	struct coqos_mem_dma_buf *cdmabuf = attach->priv;
#if KERNEL_VERSION(4, 8, 0) > LINUX_VERSION_CODE
	DEFINE_DMA_ATTRS(attrs);
#endif

	mutex_lock(&cdmabuf->mutex);
#if KERNEL_VERSION(4, 8, 0) > LINUX_VERSION_CODE
	dma_set_attr(cdmabuf->attrs, &attrs);
	dma_unmap_sg_attrs(attach->dev, sgt->sgl, sgt->nents, dir, &attrs);
#else
	dma_unmap_sg_attrs(attach->dev, sgt->sgl, sgt->nents, dir,
			   cdmabuf->attrs);
#endif
	mutex_unlock(&cdmabuf->mutex);

	sg_free_table(sgt);
	kfree(sgt);
}

#if KERNEL_VERSION(5, 9, 0) > LINUX_VERSION_CODE
static void *coqos_mem_dma_buf_vmap(struct dma_buf *dmabuf)
{
	struct coqos_mem_dma_buf *cdmabuf = dmabuf->priv;

	cdmabuf->va = coqos_mem_sg_table_vmap(cdmabuf->sgt, cdmabuf->size);

	return cdmabuf->va;
}

static void coqos_mem_dma_buf_vunmap(struct dma_buf *dmabuf, void *va)
{
	struct coqos_mem_dma_buf *cdmabuf = dmabuf->priv;

	if (cdmabuf->va == va) {
		cdmabuf->va = NULL;
		vunmap(va);
	}
}
#elif KERNEL_VERSION(5, 18, 0) > LINUX_VERSION_CODE
static int coqos_mem_dma_buf_vmap(struct dma_buf *dmabuf,
				  struct dma_buf_map *map)
{
	struct coqos_mem_dma_buf *cdmabuf = dmabuf->priv;

	cdmabuf->va = coqos_mem_sg_table_vmap(cdmabuf->sgt, cdmabuf->size);
	if (IS_ERR(cdmabuf->va))
		return PTR_ERR(cdmabuf->va);

	dma_buf_map_set_vaddr(map, cdmabuf->va);
	return 0;
}

static void coqos_mem_dma_buf_vunmap(struct dma_buf *dmabuf,
				     struct dma_buf_map *map)
{
	struct coqos_mem_dma_buf *cdmabuf = dmabuf->priv;

	if (cdmabuf->va) {
		vunmap(cdmabuf->va);
		cdmabuf->va = NULL;
	}
	dma_buf_map_clear(map);
}
#else
static int coqos_mem_dma_buf_vmap(struct dma_buf *dmabuf, struct iosys_map *map)
{
	struct coqos_mem_dma_buf *cdmabuf = dmabuf->priv;
	void *vaddr;

	if (cdmabuf->va) {
		iosys_map_set_vaddr(map, cdmabuf->va);
		return 0;
	}

	vaddr = coqos_mem_sg_table_vmap(cdmabuf->sgt, cdmabuf->size);
	if (IS_ERR(vaddr))
		return PTR_ERR(vaddr);

	cdmabuf->va = vaddr;
	iosys_map_set_vaddr(map, cdmabuf->va);
	return 0;
}

static void coqos_mem_dma_buf_vunmap(struct dma_buf *dmabuf,
				     struct iosys_map *map)
{
	struct coqos_mem_dma_buf *cdmabuf = dmabuf->priv;

	if (iosys_map_is_null(map))
		return;
	vunmap(cdmabuf->va);
	cdmabuf->va = NULL;
	iosys_map_clear(map);
}
#endif

static void coqos_mem_dma_vm_open(struct vm_area_struct *vma)
{
	struct coqos_iommu_vma *cvma = vma->vm_private_data;
	struct coqos_mem_sg_table *csgt = cvma->private_data;

	coqos_mem_open(vma);

	/* Symmetrical to coqos_mem_dma_vm_release() */
	coqos_mem_sg_table_get(csgt);
}

static void coqos_mem_dma_vm_release(struct coqos_iommu_vma *cvma)
{
	struct coqos_mem_sg_table *csgt = cvma->private_data;

	/* Symmetrical to mmap()/vma->open() */
	coqos_mem_sg_table_put(csgt);
}

#if KERNEL_VERSION(4, 16, 0) > LINUX_VERSION_CODE
typedef int vm_fault_t;
#endif

#if KERNEL_VERSION(4, 10, 0) > LINUX_VERSION_CODE
static vm_fault_t coqos_mem_dma_vm_fault(struct vm_area_struct *vma,
					 struct vm_fault *vmf)
{
#else
static vm_fault_t coqos_mem_dma_vm_fault(struct vm_fault *vmf)
{
	struct vm_area_struct *vma = vmf->vma;
#endif
	struct coqos_iommu_vma *cvma = vma->vm_private_data;

	/*
	 * If the process has access to the DMA buffer, it is mapped entirety
	 * via remap_pfn_range(). Otherwise, accessing its pages results in
	 * the page fault handler being called.
	 */

	pr_err("iommu(%08x): access violation\n", cvma->ep->id);

	return VM_FAULT_SIGBUS;
}

static const struct vm_operations_struct coqos_mem_dma_ops = {
	.open = coqos_mem_dma_vm_open,
	.close = coqos_mem_close,
	.fault = coqos_mem_dma_vm_fault,
};

static void coqos_mem_dma_unmap_range(struct coqos_iommu_vma *cvma,
				      unsigned long iova, unsigned long size)
{
	struct vm_area_struct *vma = cvma->vma;
	struct coqos_mem_sg_table *csgt = cvma->private_data;
	unsigned long offset = vma->vm_pgoff << PAGE_SHIFT;
	unsigned long vm_size = vma->vm_end - vma->vm_start;
	unsigned long va;
	unsigned int i;

	for (i = 0, va = vma->vm_start; vm_size && i < csgt->nsgs; i++) {
		unsigned long sg_iova = csgt->sgs[i].iova;
		unsigned long sg_size = csgt->sgs[i].size;
		unsigned long start;
		unsigned long end;

		if (offset >= sg_size) {
			offset -= sg_size;
			continue;
		}

		sg_size -= offset;
		if (sg_size > vm_size)
			sg_size = vm_size;

		if (!coqos_iommu_range_refine(
			    iova, iova + size, sg_iova + offset,
			    sg_iova + offset + sg_size, &start, &end))
			coqos_iommu_zap_vma_ptes(
				vma, va + (start - (sg_iova + offset)),
				end - start);

		va += sg_size;
		vm_size -= sg_size;
		offset = 0;
	}
}

static int coqos_mem_dma_buf_mmap(struct dma_buf *dmabuf,
				  struct vm_area_struct *vma)
{
	struct coqos_mem_dma_buf *cdmabuf = dmabuf->priv;
	struct coqos_iommu_ep *ep = cdmabuf->ep;
	struct coqos_mem_sg_table *csgt = cdmabuf->sgt;
	struct coqos_iommu_vma *cvma;
	unsigned long offset = vma->vm_pgoff << PAGE_SHIFT;
	unsigned long size = vma->vm_end - vma->vm_start;
	unsigned long va;
	unsigned int i;
	int rc;

	if (offset >= cdmabuf->size || cdmabuf->size - offset < size)
		return -EINVAL;

	cvma = kzalloc(sizeof(*cvma), GFP_KERNEL);
	if (!cvma)
		return -ENOMEM;

	INIT_LIST_HEAD(&cvma->list);
	cvma->ep = ep;
	cvma->mm = vma->vm_mm;
	cvma->vma = vma;
	cvma->refcnt = 1;
	cvma->unmap_range = coqos_mem_dma_unmap_range;
	cvma->release = coqos_mem_dma_vm_release;
	cvma->private_data = csgt;

	for (i = 0, va = vma->vm_start; size && i < csgt->nsgs; i++) {
		unsigned long sg_gpa = csgt->sgs[i].gpa;
		unsigned long sg_size = csgt->sgs[i].size;

		if (offset >= sg_size) {
			offset -= sg_size;
			continue;
		}

		sg_size -= offset;
		if (sg_size > size)
			sg_size = size;

		rc = remap_pfn_range(vma, va, PHYS_PFN(sg_gpa + offset),
				     sg_size, vma->vm_page_prot);
		if (rc)
			goto on_failure;

		va += sg_size;
		size -= sg_size;
		offset = 0;
	}

	vma->vm_ops = &coqos_mem_dma_ops;
	vma->vm_private_data = cvma;

	/* Symmetrical to coqos_mem_dma_vm_release() */
	coqos_mem_sg_table_get(csgt);

	/* Symmetrical to vma->close() */
	coqos_iommu_ep_get(ep);

	spin_lock(&ep->vma_lock);
	list_add_tail(&cvma->list, &ep->vma_list);
	spin_unlock(&ep->vma_lock);

	return 0;

on_failure:
	kfree(cvma);

	return rc;
}

#if KERNEL_VERSION(4, 19, 0) <= LINUX_VERSION_CODE
static int coqos_mem_dma_buf_attach(struct dma_buf *dmabuf,
				    struct dma_buf_attachment *attach)
#else
static int coqos_mem_dma_buf_attach(struct dma_buf *dmabuf, struct device *dev,
				    struct dma_buf_attachment *attach)
#endif
{
	attach->priv = dmabuf->priv;

	return 0;
}

static void coqos_mem_dma_buf_detach(struct dma_buf *dmabuf,
				     struct dma_buf_attachment *attach)
{
	attach->priv = NULL;
}

static void coqos_mem_dma_buf_release(struct dma_buf *dmabuf)
{
	struct coqos_mem_dma_buf *cdmabuf = dmabuf->priv;

	/* Symmetrical to coqos_mem_dma_create() */
	coqos_mem_sg_table_put(cdmabuf->sgt);

	kfree(cdmabuf);
}

#if KERNEL_VERSION(5, 6, 0) > LINUX_VERSION_CODE
static void *coqos_mem_dma_buf_kmap(struct dma_buf *dmabuf,
				    unsigned long page_num)
{
	return NULL;
}

static void coqos_mem_dma_buf_kunmap(struct dma_buf *dmabuf,
				     unsigned long page_num, void *address)
{
}
#endif

#if KERNEL_VERSION(4, 19, 0) > LINUX_VERSION_CODE
static void *coqos_mem_dma_buf_kmap_atomic(struct dma_buf *dmabuf,
					   unsigned long page_num)
{
	return NULL;
}

static void coqos_mem_dma_buf_kunmap_atomic(struct dma_buf *dmabuf,
					    unsigned long page_num,
					    void *address)
{
}
#endif

#ifdef ION_FLAG_CACHED
static int coqos_mem_dma_buf_get_flags(struct dma_buf *dmabuf,
				       unsigned long *flags)
{
	struct coqos_mem_dma_buf *cdmabuf = dmabuf->priv;
	*flags = cdmabuf->flags;
	return 0;
}
#endif

static const struct dma_buf_ops coqos_mem_dma_buf_ops = {
#if KERNEL_VERSION(5, 3, 0) <= LINUX_VERSION_CODE
	.cache_sgt_mapping = true,
#endif
	.map_dma_buf = coqos_mem_dma_buf_map,
	.unmap_dma_buf = coqos_mem_dma_buf_unmap,
	.vmap = coqos_mem_dma_buf_vmap,
	.vunmap = coqos_mem_dma_buf_vunmap,
	.mmap = coqos_mem_dma_buf_mmap,
	.attach = coqos_mem_dma_buf_attach,
	.detach = coqos_mem_dma_buf_detach,
	.release = coqos_mem_dma_buf_release,
#if KERNEL_VERSION(4, 11, 0) > LINUX_VERSION_CODE
	.kmap = coqos_mem_dma_buf_kmap,
	.kunmap = coqos_mem_dma_buf_kunmap,
	.kmap_atomic = coqos_mem_dma_buf_kmap_atomic,
	.kunmap_atomic = coqos_mem_dma_buf_kunmap_atomic,
#endif
#if (KERNEL_VERSION(4, 11, 0) <= LINUX_VERSION_CODE) && \
	(KERNEL_VERSION(5, 6, 0) > LINUX_VERSION_CODE)
	.map = coqos_mem_dma_buf_kmap,
	.unmap = coqos_mem_dma_buf_kunmap,
#endif
#if (KERNEL_VERSION(4, 11, 0) <= LINUX_VERSION_CODE) && \
	(KERNEL_VERSION(4, 19, 0) > LINUX_VERSION_CODE)
	.map_atomic = coqos_mem_dma_buf_kmap_atomic,
	.unmap_atomic = coqos_mem_dma_buf_kunmap_atomic,
#endif

#ifdef ION_FLAG_CACHED
	/* The callback is only present in some Android kernels or
	 * their derivatives that support ION driver and additional
	 * patches that allow adding flags to a dmabuf.*/
	.get_flags = coqos_mem_dma_buf_get_flags,
#endif
};

static int coqos_mem_dma_for_each_sg(struct coqos_iommu_ep *ep,
				     struct coqoshv_mem_data *sgs,
				     unsigned int nsgs,
				     int (*fn)(int index, unsigned long iova,
					       unsigned long gpa,
					       unsigned long size, void *data),
				     void *data)
{
	int i, n, rc;

	read_lock(&ep->root_lock);
	for (i = 0, n = 0; i < nsgs; i++) {
		unsigned long iova = sgs[i].addr;
		unsigned long size = sgs[i].length;

		while (size) {
			struct interval_tree_node *node;
			struct coqos_iommu_range *range;
			unsigned long iova_size;

			node = interval_tree_iter_first(&ep->root, iova,
							iova + size - 1);
			if (!node) {
				n = -EFAULT;
				goto on_failure;
			}

			range = container_of(node, struct coqos_iommu_range,
					     node);

			/*
			 * Here we have the same problem as described in the
			 * comment for
			 *
			 *   coqos-mem-file-ops.c / coqos_mem_iommu_fault()
			 *
			 * Thus, it is sufficient to simply check that the IOVA
			 * range exists.
			 */

			iova_size = node->last - iova + 1;
			if (iova_size > size)
				iova_size = size;

			if (fn) {
				unsigned long gpa =
					range->gpa_start + (iova - node->start);

				rc = fn(n, iova, gpa, iova_size, data);
				if (rc) {
					n = rc;
					goto on_failure;
				}
			}

			iova += iova_size;
			size -= iova_size;
			n++;
		}
	}
on_failure:
	read_unlock(&ep->root_lock);

	return n;
}

static int coqos_mem_dma_sg_add(int index, unsigned long iova,
				unsigned long gpa, unsigned long size,
				void *data)
{
	struct coqos_mem_dma_buf *cdmabuf = data;
	struct coqos_mem_sg *sg = &cdmabuf->sgt->sgs[index];

	sg->iova = iova;
	sg->gpa = gpa;
	sg->size = size;

	cdmabuf->size += size;

	return 0;
}

struct coqos_mem_dma_buf *coqos_mem_dma_create(struct coqos_iommu_ep *ep,
					       struct coqoshv_dmabuf_data *data,
					       struct coqoshv_mem_data *sgs,
					       unsigned int nsgs)
{
	struct coqos_mem_sg_table *sgt;
	struct coqos_mem_dma_buf *cdmabuf;
	DEFINE_DMA_BUF_EXPORT_INFO(info);
	unsigned int i, n = nsgs;
	int rc;

	/*
	 * In IOMMU mode, the SG list will contain IOVAs instead of GPAs. And
	 * SG elements referencing a continuous region in IOVA space may be
	 * non-continuous in GPA space. Thus, it is needed to "unpack" the
	 * SG list from IOVA to GPA space before doing anything else.
	 */
	if (ep->domain_id != NO_DOMAIN) {
		n = coqos_mem_dma_for_each_sg(ep, sgs, nsgs, NULL, NULL);
		if (n < 0)
			return ERR_PTR(n);
	}

	sgt = coqos_mem_sg_table_alloc(n);
	if (!sgt)
		return ERR_PTR(-ENOMEM);

	cdmabuf = kzalloc(sizeof(*cdmabuf), GFP_KERNEL);
	if (!cdmabuf) {
		rc = -ENOMEM;
		goto err_sgt;
	}

	cdmabuf->ep = ep;
	cdmabuf->sgt = sgt;
	mutex_init(&cdmabuf->mutex);

	cdmabuf->attrs = DMA_ATTR_SKIP_CPU_SYNC;

	if (data->attrs & COQOSHV_DMABUF_ATTR_FORCE_COHERENT)
		cdmabuf->attrs |= DMA_ATTR_FORCE_COHERENT;

	if (data->attrs & COQOSHV_DMABUF_ATTR_DONT_SKIP_CPU_SYNC)
		cdmabuf->attrs &= ~DMA_ATTR_SKIP_CPU_SYNC;

#ifdef ION_FLAG_CACHED
	cdmabuf->flags = ION_FLAG_CACHED;
	if (data->attrs & COQOSHV_DMABUF_ATTR_CPU_NONCACHEABLE)
		cdmabuf->flags &= ~ION_FLAG_CACHED;
#endif

	if (ep->domain_id != NO_DOMAIN) {
		rc = coqos_mem_dma_for_each_sg(ep, sgs, nsgs,
					       coqos_mem_dma_sg_add, cdmabuf);
		if (rc < 0)
			goto err_cdmabuf;
	} else {
		for (i = 0; i < n; i++) {
			struct coqos_mem_sg *sg = &sgt->sgs[i];

			sg->gpa = sgs[i].addr;
			sg->size = sgs[i].length;

			cdmabuf->size += sg->size;
		}
	}

	info.ops = &coqos_mem_dma_buf_ops;
	info.size = cdmabuf->size;
	info.flags = data->flags;
	info.priv = cdmabuf;

	cdmabuf->dmabuf = dma_buf_export(&info);
	if (IS_ERR(cdmabuf->dmabuf)) {
		rc = PTR_ERR(cdmabuf->dmabuf);
		goto err_cdmabuf;
	}

	rc = dma_buf_fd(cdmabuf->dmabuf, O_CLOEXEC);
	if (rc < 0) {
		dma_buf_put(cdmabuf->dmabuf);
		return ERR_PTR(rc);
	}

	data->fd = rc;
	data->size = cdmabuf->size;

	return cdmabuf;

err_cdmabuf:
	kfree(cdmabuf);
err_sgt:
	coqos_mem_sg_table_put(sgt);

	return ERR_PTR(rc);
}

void coqos_mem_dma_destroy(struct coqos_mem_dma_buf *cdmabuf)
{
	/*
	 * Causes the file descriptor to be closed and the
	 * coqos_mem_dma_buf_release() function to be called.
	 */
	dma_buf_put(cdmabuf->dmabuf);
}

#if KERNEL_VERSION(5, 15, 0) <= LINUX_VERSION_CODE
MODULE_IMPORT_NS(DMA_BUF);
#endif
