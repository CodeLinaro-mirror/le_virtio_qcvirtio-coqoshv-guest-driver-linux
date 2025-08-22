/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include "coqos-mem-priv.h"

#include <asm/io.h>
#include <linux/anon_inodes.h>
#include <linux/file.h>

int coqos_mem_anon_create_fd(struct coqos_mem_region *region,
			     struct coqos_iommu_ep *ep, struct coqos_mem_fd *fd)
{
	struct coqos_mem_data *data;
	int rc;

	if (!region || !ep)
		return -EINVAL;

	data = coqos_mem_data_alloc(region, ep);
	if (!data)
		return -ENOMEM;

	fd->file = anon_inode_getfile("coqos-mem-anon", &coqos_mem_file_ops,
				      data, O_RDWR);
	if (IS_ERR(fd->file)) {
		rc = PTR_ERR(fd->file);
		goto on_failure;
	}

	fd->fd = get_unused_fd_flags(fd->flags);
	if (fd->fd < 0) {
		rc = fd->fd;
		goto on_failure;
	}

	fd_install(fd->fd, fd->file);

	/* Symmetrical to coqos_mem_file_release() */
	coqos_iommu_ep_get(ep);

	return 0;

on_failure:
	if (IS_ERR(fd->file))
		kfree(data);
	else
		fput(fd->file);

	fd->file = NULL;
	fd->fd = -1;

	return rc;
}

struct coqos_mem_region *coqos_mem_anon_alloc(unsigned long size)
{
	struct coqos_mem_region *region;
	unsigned long area_size = PAGE_ALIGN(size);
	void *area;

	area = alloc_pages_exact(area_size, GFP_KERNEL);
	if (!area)
		return NULL;

	memset(area, 0, area_size);

	region = kzalloc(sizeof(*region), GFP_KERNEL);
	if (!region) {
		free_pages_exact(area, area_size);
		return NULL;
	}

	region->address = virt_to_phys(area);
	region->size = area_size;
	region->page_size = PAGE_SIZE;
	region->vm_flags = COQOS_VM_F_MEM;
	region->create_fd = coqos_mem_anon_create_fd;
	region->close_fd = coqos_mem_close_fd;

	return region;
}

void coqos_mem_anon_free(struct coqos_mem_region *region)
{
	free_pages_exact(coqos_mem_anon_area(region), region->size);
	kfree(region);
}

void *coqos_mem_anon_area(struct coqos_mem_region *region)
{
	return phys_to_virt(region->address);
}
