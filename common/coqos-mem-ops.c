/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include "coqos-mem-priv.h"

void coqos_mem_open(struct vm_area_struct *vma)
{
	struct coqos_iommu_vma *cvma = vma->vm_private_data;
	struct coqos_iommu_vma *new_cvma;

	new_cvma = kzalloc(sizeof(*new_cvma), GFP_KERNEL);

	/* Since we can't return an error from open() */
	BUG_ON(!new_cvma);

	INIT_LIST_HEAD(&new_cvma->list);
	new_cvma->ep = cvma->ep;
	new_cvma->mm = vma->vm_mm;
	new_cvma->vma = vma;
	new_cvma->refcnt = 1;
	new_cvma->release = cvma->release;
	new_cvma->private_data = cvma->private_data;

	/* Symmetrical to coqos_mem_close() */
	coqos_iommu_ep_get(cvma->ep);

	spin_lock(&cvma->ep->vma_lock);
	list_add_tail(&new_cvma->list, &cvma->ep->vma_list);
	spin_unlock(&cvma->ep->vma_lock);

	vma->vm_private_data = new_cvma;
}

void coqos_mem_close(struct vm_area_struct *vma)
{
	struct coqos_iommu_vma *cvma = vma->vm_private_data;
	unsigned int refcnt;

	BUG_ON(!cvma);

	vma->vm_private_data = NULL;

	spin_lock(&cvma->ep->vma_lock);
	if (!(refcnt = --cvma->refcnt))
		list_del(&cvma->list);
	else
		cvma->vma = NULL;
	spin_unlock(&cvma->ep->vma_lock);

	if (refcnt)
		return;

	if (cvma->release)
		cvma->release(cvma);

	/* Symmetrical to mmap()/coqos_mem_open() */
	coqos_iommu_ep_put(cvma->ep);

	kfree(cvma);
}
