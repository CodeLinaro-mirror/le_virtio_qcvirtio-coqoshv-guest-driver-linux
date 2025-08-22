/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include "coqos-mem-priv.h"

#include <linux/kthread.h>
#include <linux/module.h>

#if KERNEL_VERSION(5, 7, 0) > LINUX_VERSION_CODE
#include <linux/highmem.h>
#include <linux/mmu_context.h>
#endif

#if KERNEL_VERSION(4, 10, 0) > LINUX_VERSION_CODE
static inline void mmget(struct mm_struct *mm)
{
	atomic_inc(&mm->mm_users);
}
#else
#include <linux/sched/mm.h>
#endif

static int coqos_iommu_update_iova_tree(struct coqos_iommu_cmd *cmd)
{
	struct coqos_iommu_ep *ep = cmd->ep;
	unsigned long iova_start;
	unsigned long iova_end;
	int rc = 0;

	switch (cmd->type) {
	case COQOS_IOMMU_CMD_SET_DOMAIN:
		/* Reset the whole tree */
		iova_start = 0ULL;
		iova_end = 0ULL - 1;

		break;
	case COQOS_IOMMU_CMD_UNMAP_RANGE:
		if (ep->domain_id == NO_DOMAIN)
			return -EINVAL;

		iova_start = cmd->iova_start;
		iova_end = cmd->iova_end;

		break;
	default:
		return -EINVAL;
	}

	write_lock(&ep->root_lock);
	for (;;) {
		struct interval_tree_node *node;
		struct coqos_iommu_range *range;

		node = interval_tree_iter_first(&ep->root, iova_start,
						iova_end);
		if (!node)
			break;

		if (node->start < iova_start || iova_end < node->last) {
			rc = -ERANGE;
			break;
		}

		range = container_of(node, struct coqos_iommu_range, node);
		interval_tree_remove(&range->node, &ep->root);
		kfree(range);
	}
	write_unlock(&ep->root_lock);

	return rc;
}

static int coqos_iommu_process_vma(struct coqos_iommu_cmd *cmd,
				   struct coqos_iommu_vma *cvma)
{
	struct coqos_iommu_ep *ep = cmd->ep;
	struct vm_area_struct *vma = cvma->vma;

	switch (cmd->type) {
	case COQOS_IOMMU_CMD_SET_DOMAIN:
		ep->domain_id = cmd->domain_id;
		coqos_iommu_zap_vma_ptes(vma, vma->vm_start,
					 vma->vm_end - vma->vm_start);
		break;
	case COQOS_IOMMU_CMD_UNMAP_RANGE:
		cvma->unmap_range(cvma, cmd->iova_start,
				  cmd->iova_end - cmd->iova_start + 1);
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

#if KERNEL_VERSION(5, 7, 0) > LINUX_VERSION_CODE
static int coqos_iommu_process_mm(struct coqos_iommu_cmd *cmd,
				  struct coqos_iommu_vma *cvma)
{
	int rc = 0;

	if (down_write_killable(&cvma->mm->mmap_sem))
		return -EINTR;
	if (cvma->vma) {
		mm_segment_t oldfs = get_fs();

		set_fs(USER_DS);
		use_mm(cvma->mm);

		rc = coqos_iommu_process_vma(cmd, cvma);

		unuse_mm(cvma->mm);
		set_fs(oldfs);
	}
	up_write(&cvma->mm->mmap_sem);

	return rc;
}
#else
static int coqos_iommu_process_mm(struct coqos_iommu_cmd *cmd,
				  struct coqos_iommu_vma *cvma)
{
	int rc = 0;

	if (mmap_write_lock_killable(cvma->mm))
		return -EINTR;
	if (cvma->vma) {
		kthread_use_mm(cvma->mm);

		rc = coqos_iommu_process_vma(cmd, cvma);

		kthread_unuse_mm(cvma->mm);
	}
	mmap_write_unlock(cvma->mm);

	return rc;
}
#endif

static int coqos_iommu_process(struct coqos_iommu_cmd *cmd)
{
	struct coqos_iommu_ep *ep = cmd->ep;
	struct coqos_iommu_vma *cvma;
	struct list_head cvmas;
	int rc = 0;

	rc = coqos_iommu_update_iova_tree(cmd);
	if (rc)
		return rc;

	INIT_LIST_HEAD(&cvmas);

	/* Get all currently existing VMAs */
	spin_lock(&ep->vma_lock);
	while (!list_empty(&ep->vma_list)) {
		cvma = list_first_entry(&ep->vma_list, struct coqos_iommu_vma,
					list);

		list_move_tail(&cvma->list, &cvmas);
		cvma->refcnt++;
		mmget(cvma->mm);
	}
	spin_unlock(&ep->vma_lock);

	/* Process a command for each of the VMAs */
	list_for_each_entry(cvma, &cvmas, list) {
		__set_current_state(TASK_RUNNING);

		rc = coqos_iommu_process_mm(cmd, cvma);
		if (rc)
			break;

		if (need_resched())
			schedule();
	}

	/* Put all processed VMAs */
	spin_lock(&ep->vma_lock);
	while (!list_empty(&cvmas)) {
		cvma = list_first_entry(&cvmas, struct coqos_iommu_vma, list);

		mmput(cvma->mm);

		if (--cvma->refcnt == 0) {
			list_del(&cvma->list);
			if (cvma->release)
				cvma->release(cvma);
			kfree(cvma);
			coqos_iommu_ep_put(ep);
		} else {
			list_move_tail(&cvma->list, &ep->vma_list);
		}
	}
	spin_unlock(&ep->vma_lock);

	return rc;
}

/*
 * It is possible to manage the memory mappings of any process from the kernel.
 * To do this, we first need to switch to using the appropriate struct mm_struct
 * (thus, using the appropriate page table). The kernel provides API for this,
 * which can be used in the kernel thread context.
 */
static int coqos_iommu_mm_task_fn(void *data)
{
	struct coqos_iommu *iommu = data;
	struct coqos_iommu_cmd *cmd, *next;
	struct llist_node *node;

	for (;;) {
		set_current_state(TASK_INTERRUPTIBLE);

		if (kthread_should_stop()) {
			__set_current_state(TASK_RUNNING);
			break;
		}

		node = llist_del_all(&iommu->mm_queue);
		if (!node)
			schedule();

		node = llist_reverse_order(node);

		llist_for_each_entry_safe(cmd, next, node, node) {
			__set_current_state(TASK_RUNNING);

			cmd->rc = coqos_iommu_process(cmd);

			complete(&cmd->notify);

			if (need_resched())
				schedule();
		}
	}

	return 0;
}

struct coqos_iommu *coqos_iommu_create(void)
{
	struct coqos_iommu *iommu;

	iommu = kzalloc(sizeof(*iommu), GFP_KERNEL);
	if (!iommu)
		return NULL;

	INIT_LIST_HEAD(&iommu->ep_list);
	spin_lock_init(&iommu->ep_lock);
	init_llist_head(&iommu->mm_queue);

	iommu->mm_task =
		kthread_create(coqos_iommu_mm_task_fn, iommu, "coqos-iommu-mm");
	if (IS_ERR(iommu->mm_task)) {
		kfree(iommu);
		return NULL;
	}

	wake_up_process(iommu->mm_task);

	return iommu;
}

void coqos_iommu_destroy(struct coqos_iommu *iommu)
{
	BUG_ON(!list_empty(&iommu->ep_list));

	kthread_stop(iommu->mm_task);

	kfree(iommu->umem);
	kfree(iommu);
}

struct coqos_iommu_ep *coqos_iommu_ep_create(struct coqos_iommu *iommu,
					     struct device *dev)
{
	struct coqos_iommu_ep *ep;

	/* Symmetrical to coqos_iommu_ep_put() */
	if (!try_module_get(THIS_MODULE))
		return ERR_PTR(-ENODEV);

	ep = kzalloc(sizeof(*ep), GFP_KERNEL);
	if (!ep) {
		module_put(THIS_MODULE);

		return ERR_PTR(-ENOMEM);
	}

	INIT_LIST_HEAD(&ep->list);
	ep->iommu = iommu;
	ep->id = -1;
	ep->domain_id = NO_DOMAIN;
	ep->root = RB_ROOT_CACHED;
	rwlock_init(&ep->root_lock);
	INIT_LIST_HEAD(&ep->vma_list);
	spin_lock_init(&ep->vma_lock);
	ep->dev = dev;
	ep->refcnt = 1;

	spin_lock(&iommu->ep_lock);
	list_add_tail(&ep->list, &iommu->ep_list);
	spin_unlock(&iommu->ep_lock);

	return ep;
}

struct coqos_iommu_ep *coqos_iommu_ep_get(struct coqos_iommu_ep *ep)
{
	spin_lock(&ep->iommu->ep_lock);
	ep->refcnt++;
	spin_unlock(&ep->iommu->ep_lock);

	return ep;
}

void coqos_iommu_ep_put(struct coqos_iommu_ep *ep)
{
	unsigned int refcnt;

	if (!ep)
		return;

	spin_lock(&ep->iommu->ep_lock);
	if (!(refcnt = --ep->refcnt))
		list_del(&ep->list);
	spin_unlock(&ep->iommu->ep_lock);

	if (refcnt)
		return;

	kfree(ep);

	/* Symmetrical to coqos_iommu_ep_create() */
	module_put(THIS_MODULE);
}

void coqos_iommu_ep_set_id(struct coqos_iommu_ep *ep, unsigned int id)
{
	spin_lock(&ep->iommu->ep_lock);
	ep->id = id;
	spin_unlock(&ep->iommu->ep_lock);
}

int coqos_iommu_set_unified_region(struct coqos_iommu *iommu,
				   struct coqos_mem_region *regions,
				   unsigned int nregions)
{
	unsigned long start = regions[0].address;
	unsigned long end = start + regions[0].size;
	unsigned int i;

	for (i = 1; i < nregions; i++) {
		if (start > regions[i].address)
			start = regions[i].address;
		if (end < regions[i].address + regions[i].size)
			end = regions[i].address + regions[i].size;
	}

	iommu->umem = kzalloc(sizeof(*iommu->umem), GFP_KERNEL);
	if (!iommu->umem)
		return -ENOMEM;

	iommu->umem->address = start;
	iommu->umem->size = end - start;
	iommu->umem->page_size = PAGE_SIZE;
	iommu->umem->create_fd = coqos_mem_create_fd;
	iommu->umem->close_fd = coqos_mem_close_fd;
	iommu->umem_segments = regions;
	iommu->umem_nsegments = nregions;

	return 0;
}

void coqos_iommu_ep_use_unified_region(struct coqos_iommu_ep *ep)
{
	ep->use_unified_region = 1;
}
