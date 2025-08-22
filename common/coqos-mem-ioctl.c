/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include "coqos-mem-priv.h"

#include <linux/file.h>
#include <linux/module.h>
#include <linux/uaccess.h>

#include <uapi/linux/coqoshv.h>

static long coqos_mem_region_info(struct coqos_iommu_ep *ep,
				  struct coqos_mem_region *regions,
				  unsigned int nregions,
				  struct coqoshv_memregion __user *uinfo)
{
	struct coqoshv_memregion info;
	struct coqos_mem_region *region;
	struct coqos_mem_fd fd = {
		.fd = -1,
		.flags = O_CLOEXEC,
	};

	if (!nregions)
		return -ENODATA;

	if (copy_from_user(&info, uinfo, sizeof(info)))
		return -EFAULT;

	if (ep->use_unified_region)
		nregions = 1;

	if (info.index >= nregions)
		return -ENOENT;

	if (info.flags & ~COQOSHV_MEMREG_SUPPORTED_FLAGS)
		return -EINVAL; /* Unsupported flags are set */

	if (ep->use_unified_region)
		region = ep->iommu->umem;
	else
		region = &regions[info.index];

	info.address = region->address;
	info.size = region->size;

	if (info.flags & COQOSHV_MEMREG_FD) {
		int rc;

		if (!region->create_fd || !region->close_fd)
			return -EPERM;

		rc = region->create_fd(region, ep, &fd);
		if (rc)
			return rc;

		info.fd = fd.fd;

		if (info.flags & COQOSHV_MEMREG_HUGEPAGE) {
			info.page_size = region->page_size;
			info.offset = region->va_offset;
		}
	}

	if (copy_to_user(uinfo, &info, sizeof(*uinfo))) {
		if (fd.fd != -1)
			region->close_fd(region, &fd);
		return -EFAULT;
	}

	return 0;
}

static long coqos_mem_dmabuf_export(struct coqos_iommu_ep *ep,
				    struct coqoshv_dmabuf_data __user *udata)
{
	struct coqos_mem_dma_buf *cdmabuf;
	struct coqoshv_dmabuf_data data;
	struct coqoshv_mem_data *sgs;
	unsigned int nsgs;
	long rc = 0;

	if (copy_from_user(&data, udata, sizeof(data)))
		return -EFAULT;

	if (!data.sg_list_addr || !data.sg_elem_count ||
	    data.sg_elem_count > COQOSHV_MAX_MEMDATA_ENTRIES)
		return -EINVAL;

	if (data.flags != O_RDONLY && data.flags != O_WRONLY &&
	    data.flags != O_RDWR)
		return -EINVAL;

	if (data.attrs & ~COQOSHV_DMABUF_SUPPORTED_ATTRS)
		return -EINVAL;

	nsgs = data.sg_elem_count;

	sgs = kcalloc(nsgs, sizeof(*sgs), GFP_KERNEL);
	if (!sgs)
		return -ENOMEM;

	if (copy_from_user(sgs, (void __user *)data.sg_list_addr,
			   nsgs * sizeof(*sgs))) {
		rc = -EFAULT;
		goto on_failure;
	}

	data.fd = -1;
	data.size = 0;

	cdmabuf = coqos_mem_dma_create(ep, &data, sgs, nsgs);
	if (IS_ERR(cdmabuf)) {
		rc = PTR_ERR(cdmabuf);
		goto on_failure;
	}

	if (copy_to_user(udata, &data, sizeof(*udata))) {
		put_unused_fd(data.fd);
		coqos_mem_dma_destroy(cdmabuf);
		rc = -EFAULT;
	}

on_failure:
	kfree(sgs);

	return rc;
}

static struct coqos_iommu_cmd *coqos_iommu_cmd_alloc(struct coqos_iommu_ep *ep)
{
	struct coqos_iommu_cmd *cmd;

	cmd = kzalloc(sizeof(*cmd), GFP_KERNEL);
	if (!cmd)
		return NULL;

	cmd->ep = ep;
	cmd->rc = -EIO;
	init_completion(&cmd->notify);

	return cmd;
}

static int coqos_iommu_cmd_exec(struct coqos_iommu_ep *ep,
				struct coqos_iommu_cmd *cmd)
{
	int rc;

	llist_add(&cmd->node, &ep->iommu->mm_queue);
	wake_up_process(ep->iommu->mm_task);
	wait_for_completion(&cmd->notify);

	rc = cmd->rc;

	kfree(cmd);

	return rc;
}

static struct coqos_iommu_ep *coqos_iommu_find_ep(struct coqos_iommu *iommu,
						  unsigned int domain_id,
						  unsigned int ep_id)
{
	struct coqos_iommu_ep *ep;

	spin_lock(&iommu->ep_lock);
	list_for_each_entry(ep, &iommu->ep_list, list) {
		/*
		 * In the case of the ATTACH request, both domain_id and ep_id
		 * are specified, and it's required to check that no one has yet
		 * attached to this domain.
		 */
		if (ep_id != NO_EP && domain_id != NO_DOMAIN &&
		    ep->domain_id == domain_id) {
			spin_unlock(&iommu->ep_lock);

			return ERR_PTR(-ENOTSUPP);
		}

		/*
		 * Then we simply search for either the ep_id value (if
		 * specified) or the domain_id value.
		 */
		if ((ep_id != NO_EP && ep->id == ep_id) ||
		    ep->domain_id == domain_id) {
			/*
			 * We need to get the reference so that the endpoint is
			 * not removed while the request is being processed.
			 *
			 * All request handlers must put this reference at the
			 * end of their work.
			 */
			ep->refcnt++;

			goto on_found;
		}
	}
	ep = NULL; /* not found */
on_found:
	spin_unlock(&iommu->ep_lock);

	if (!ep)
		return ERR_PTR(-ENOENT);

	return ep;
}

static long coqos_iommu_set_domain(struct coqos_iommu *iommu,
				   unsigned int domain_id, unsigned int ep_id)
{
	struct coqos_iommu_ep *ep;
	struct coqos_iommu_cmd *cmd;
	long rc;

	ep = coqos_iommu_find_ep(iommu, domain_id, ep_id);
	if (IS_ERR(ep))
		return PTR_ERR(ep);

	cmd = coqos_iommu_cmd_alloc(ep);
	if (cmd) {
		cmd->type = COQOS_IOMMU_CMD_SET_DOMAIN;
		cmd->domain_id = domain_id;

		rc = coqos_iommu_cmd_exec(ep, cmd);
	} else {
		rc = -ENOMEM;
	}

	/* Symmetrical to coqos_iommu_find_ep() */
	coqos_iommu_ep_put(ep);

	return rc;
}

static long coqos_iommu_attach(struct coqos_iommu *iommu,
			       struct coqoshv_iommu_attach __user *uattach)
{
	struct coqoshv_iommu_attach attach;

	if (copy_from_user(&attach, uattach, sizeof(attach)))
		return -EFAULT;

	return coqos_iommu_set_domain(iommu, attach.domain, attach.endpoint);
}

static long coqos_iommu_detach(struct coqos_iommu *iommu,
			       struct coqoshv_iommu_detach __user *udetach)
{
	struct coqoshv_iommu_detach detach;

	if (copy_from_user(&detach, udetach, sizeof(detach)))
		return -EFAULT;

	return coqos_iommu_set_domain(iommu, NO_DOMAIN, detach.endpoint);
}

static long coqos_iommu_map(struct coqos_iommu *iommu,
			    struct coqoshv_iommu_map __user *umap)
{
	struct coqoshv_iommu_map map;
	struct coqos_iommu_ep *ep;
	struct interval_tree_node *node;
	struct coqos_iommu_range *range;
	long rc = 0;

	if (copy_from_user(&map, umap, sizeof(map)))
		return -EFAULT;

	if (map.virt_start >= map.virt_end || (map.virt_start & ~PAGE_MASK) ||
	    ((map.virt_end + 1) & ~PAGE_MASK) || (map.phys_start & ~PAGE_MASK))
		return -ERANGE;

	ep = coqos_iommu_find_ep(iommu, map.domain, NO_EP);
	if (IS_ERR(ep))
		return PTR_ERR(ep);

	range = kzalloc(sizeof(*range), GFP_KERNEL);
	if (range) {
		range->node.start = map.virt_start;
		range->node.last = map.virt_end;
		range->gpa_start = map.phys_start;
		range->access = map.flags;

		write_lock(&ep->root_lock);
		node = interval_tree_iter_first(&ep->root, map.virt_start,
						map.virt_end);
		if (!node) {
			interval_tree_insert(&range->node, &ep->root);
		} else {
			kfree(range);
			rc = -EINVAL;
		}
		write_unlock(&ep->root_lock);
	} else {
		rc = -ENOMEM;
	}

	/* Symmetrical to coqos_iommu_find_ep() */
	coqos_iommu_ep_put(ep);

	return rc;
}

static long coqos_iommu_unmap(struct coqos_iommu *iommu,
			      struct coqoshv_iommu_unmap __user *uunmap)
{
	struct coqoshv_iommu_unmap unmap;
	struct coqos_iommu_ep *ep;
	struct coqos_iommu_cmd *cmd;
	long rc;

	if (copy_from_user(&unmap, uunmap, sizeof(unmap)))
		return -EFAULT;

	ep = coqos_iommu_find_ep(iommu, unmap.domain, NO_EP);
	if (IS_ERR(ep))
		return PTR_ERR(ep);

	cmd = coqos_iommu_cmd_alloc(ep);
	if (cmd) {
		cmd->type = COQOS_IOMMU_CMD_UNMAP_RANGE;
		cmd->iova_start = unmap.virt_start;
		cmd->iova_end = unmap.virt_end;

		rc = coqos_iommu_cmd_exec(ep, cmd);
	} else {
		rc = -ENOMEM;
	}

	/* Symmetrical to coqos_iommu_find_ep() */
	coqos_iommu_ep_put(ep);

	return rc;
}

static long
coqos_iommu_get_ep_status(struct coqos_iommu_ep *ep,
			  struct coqoshv_iommu_iova2va __user *ustatus)
{
	struct coqoshv_iommu_iova2va status;

	memset(&status, 0, sizeof(status));

	if (ep->domain_id != NO_DOMAIN)
		status.iommu_status = COQOSHV_IOMMU_S_ATTACHED;

	if (copy_to_user(ustatus, &status, sizeof(*ustatus)))
		return -EFAULT;

	return 0;
}

static long coqos_iommu_set_va_base(struct coqos_iommu_ep *ep,
				    struct coqoshv_iommu_range __user *urange)
{
	struct coqoshv_iommu_range range;

	if (copy_from_user(&range, urange, sizeof(range)))
		return -EFAULT;

	ep->coqos_va_base = range.start;

	return 0;
}

static long coqos_iommu_reset(struct coqos_iommu *iommu)
{
	struct coqos_iommu_ep *ep;
	struct list_head eps;
	struct coqos_iommu_cmd *cmd;
	long rc = 0;

	INIT_LIST_HEAD(&eps);

	/* Get all endpoints that need to be reset */
	spin_lock(&iommu->ep_lock);
	list_for_each_entry(ep, &iommu->ep_list, list) {
		if (ep->domain_id != NO_DOMAIN) {
			ep->refcnt++;
			list_move_tail(&ep->list, &eps);
		}
	}
	spin_unlock(&iommu->ep_lock);

	/* Reset endpoints: detach from the IOMMU domain */
	list_for_each_entry(ep, &eps, list) {
		cmd = coqos_iommu_cmd_alloc(ep);
		if (!cmd) {
			rc = -ENOMEM;
			break;
		}

		cmd->type = COQOS_IOMMU_CMD_SET_DOMAIN;
		cmd->domain_id = NO_DOMAIN;

		rc = coqos_iommu_cmd_exec(ep, cmd);
		if (rc)
			break;
	}

	/* Put all processed endpoints */
	spin_lock(&iommu->ep_lock);
	while (!list_empty(&eps)) {
		ep = list_first_entry(&eps, struct coqos_iommu_ep, list);

		if (--ep->refcnt == 0) {
			list_del(&ep->list);

			kfree(ep);

			/* Symmetrical to coqos_iommu_ep_create() */
			module_put(THIS_MODULE);
		} else {
			list_move_tail(&ep->list, &iommu->ep_list);
		}
	}
	spin_unlock(&iommu->ep_lock);

	return rc;
}

long coqos_mem_ioctl(struct coqos_iommu *iommu, struct coqos_iommu_ep *ep,
		     struct coqos_mem_region *regions, unsigned int nregions,
		     unsigned int cmd, unsigned long arg)
{
	void __user *argp = (void __user *)arg;

	switch (cmd) {
	case COQOSHV_MEMREGION:
		return coqos_mem_region_info(ep, regions, nregions, argp);
	case COQOSHV_CREATEDMABUF:
		return coqos_mem_dmabuf_export(ep, argp);
	case COQOSHV_IOMMU_ATTACH:
		return coqos_iommu_attach(iommu, argp);
	case COQOSHV_IOMMU_DETACH:
		return coqos_iommu_detach(iommu, argp);
	case COQOSHV_IOMMU_MAP:
		return coqos_iommu_map(iommu, argp);
	case COQOSHV_IOMMU_UNMAP:
		return coqos_iommu_unmap(iommu, argp);
	case COQOSHV_IOMMU_IOVA2VA:
		return coqos_iommu_get_ep_status(ep, argp);
	case COQOSHV_IOMMU_DEV_VA:
		return coqos_iommu_set_va_base(ep, argp);
	case COQOSHV_IOMMU_RESET:
		return coqos_iommu_reset(iommu);
	default:
		return -ENOTTY;
	}
}
