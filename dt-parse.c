/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include "coqoshv.h"

#include <linux/io.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>

/* Size of COQOS VIRTIO protocol area for each device */
#define COQOS_VIRTIO_AREA_SIZE 4096ULL

#ifndef CONFIG_OF
#if KERNEL_VERSION(4, 14, 0) > LINUX_VERSION_CODE
static inline int of_n_addr_cells(struct device_node *np)
{
	return 0;
}

static inline int of_n_size_cells(struct device_node *np)
{
	return 0;
}
#endif /* 4.14 */
static inline u64 of_read_number(const __be32 *cell, int size)
{
	return 0;
}
#endif /* CONFIG_OF */

static int coqos_property_read_u32(const struct device_node *np,
				   const char *propname, u32 *out_value)
{
	char fullname[128];
	int ret;

	strlcpy(fullname, "coqos,", sizeof(fullname));
	strlcat(fullname, propname, sizeof(fullname));

	ret = of_property_read_u32(np, fullname, out_value);
	if (!ret) {
		strlcpy(fullname, "opsy,", sizeof(fullname));
		strlcat(fullname, propname, sizeof(fullname));
		ret = of_property_read_u32(np, fullname, out_value);
	}

	return ret;
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
static inline void __iomem *devm_ioremap_nocache(struct device *dev,
						 resource_size_t offset,
						 resource_size_t size)
{
	/* ioremap is nocache by default since kernel v5.6 */
	return devm_ioremap(dev, offset, size);
}
#endif

static struct coqoshv_kernel_channel *
coqoshv_alloc_channel(struct platform_device *pdev, unsigned int id,
		      unsigned int gate_id, unsigned int fake_mmio_gate_id,
		      int irqnum)
{
	struct coqoshv_kernel_channel *chan;

	chan = devm_kzalloc(&pdev->dev, sizeof(*chan), GFP_KERNEL);
	if (!chan)
		return NULL;

	chan->id = id;
	chan->gate_id = gate_id;
	chan->fake_mmio_gate_id = fake_mmio_gate_id;
	chan->irqnum = irqnum;
	INIT_LIST_HEAD(&chan->list);

	return chan;
}

static int coqoshv_parse_channel(struct platform_device *pdev,
				 struct device_node *node)
{
	struct coqoshv_guest_dev *guest = dev_get_drvdata(&pdev->dev);
	struct coqoshv_kernel_channel *chan;
	char name[11]; // channelXXX
	unsigned int id;
	unsigned int irqnum;
	unsigned int loc_gateid;
	unsigned int rem_gateid;
	int rc;

	rc = of_property_read_u32(node, "channel-id", &id);
	if (rc) {
		dev_err(&pdev->dev, "%s has no 'channel-id' property.\n",
			node->name);
		return rc;
	}

	snprintf(name, sizeof(name), "channel%u", id);

	irqnum = platform_get_irq_byname(pdev, name);
	if (irqnum < 0)
		return irqnum;

	rc = of_property_read_u32(node, "loc-gate-id", &loc_gateid);
	if (rc) {
		dev_err(&pdev->dev, "%s has no 'loc-gate-id' property.\n",
			node->name);
		return rc;
	}

	rc = of_property_read_u32(node, "rem-gate-id", &rem_gateid);
	if (rc) {
		dev_err(&pdev->dev, "%s has no 'rem-gate-id' property.\n",
			node->name);
		return rc;
	}

	chan = coqoshv_alloc_channel(pdev, id, loc_gateid, rem_gateid, irqnum);
	if (!chan)
		return -ENOMEM;

	list_add(&chan->list, &guest->channels);

	return 0;
}

static struct coqoshv_kernel_channel *
coqoshv_channel_find(struct coqoshv_guest_dev *guest, unsigned int id)
{
	struct coqoshv_kernel_channel *chan;

	list_for_each_entry(chan, &guest->channels, list)
		if (chan->id == id)
			return chan;

	return NULL;
}

static int coqoshv_parse_reg(struct platform_device *pdev,
			     struct device_node *node, unsigned int index,
			     struct resource *res)
{
	int address_cells;
	int size_cells;
	int reg_cells;
	resource_size_t length;
	struct property *property;

	address_cells = of_n_addr_cells(node);
	size_cells = of_n_size_cells(node);
	reg_cells = address_cells + size_cells;

	property = of_find_property(node, "reg", NULL);
	if (!property) {
		dev_err(&pdev->dev, "%s has no 'reg[%u]' property.\n",
			node->name, index);
		return -EINVAL;
	}

	if (property->length < (index + 1) * reg_cells * sizeof(u32))
		return -ENOENT;

	res->start = of_read_number((const __be32 *)property->value +
					    reg_cells * index,
				    address_cells);
	length = of_read_number((const __be32 *)property->value +
					reg_cells * index + address_cells,
				size_cells);
	res->end = res->start + length - 1;
	res->flags = IORESOURCE_MEM;
	res->name = NULL;

	return 0;
}

static struct coqoshv_mmio_dev *
coqoshv_alloc_mmio(struct platform_device *pdev, unsigned int id,
		   unsigned long address, unsigned long size, unsigned int tag)
{
	struct coqoshv_mmio_dev *mmio;

	mmio = devm_kzalloc(&pdev->dev, sizeof(*mmio), GFP_KERNEL);
	if (!mmio)
		return NULL;

	mmio->mem.address = address;
	mmio->mem.size = size;
	mmio->mem.create_fd = coqos_mem_anon_create_fd;
	mmio->mem.close_fd = coqos_mem_close_fd;
	mmio->id = id;
	mmio->tag = tag;
	INIT_LIST_HEAD(&mmio->shmems);
	INIT_LIST_HEAD(&mmio->io_fds);
	rwlock_init(&mmio->io_lock);
	INIT_LIST_HEAD(&mmio->list);
	mmio->iommu_ep_tag = COQOSHV_MMIO_TAG_GENERIC;

	return mmio;
}

static int coqoshv_parse_mmio(struct platform_device *pdev,
			      struct device_node *node)
{
	struct coqoshv_guest_dev *guest = dev_get_drvdata(&pdev->dev);
	struct coqoshv_mmio_dev *mmio;
	struct resource res;
	struct device_node *child;
	unsigned int tag;
	int i;
	int rc;

	if (of_property_read_u32(node, "tag", &tag))
		tag = COQOSHV_MMIO_TAG_GENERIC;

	rc = coqoshv_parse_reg(pdev, node, 0, &res);
	if (rc)
		return rc;

	mmio = coqoshv_alloc_mmio(pdev, guest->mmio_next_id++, res.start,
				  resource_size(&res), tag);
	if (!mmio)
		return -ENOMEM;

	rc = of_property_read_u32(node, "channel-id", &mmio->channel_id);
	if (rc) {
		dev_err(&pdev->dev, "%s has no 'channel-id' property.\n",
			node->name);
		return rc;
	}

	mmio->mem_noncached = devm_ioremap_nocache(
		&pdev->dev, mmio->mem.address, mmio->mem.size);
	if (!mmio->mem_noncached) {
		dev_err(&pdev->dev, "%s ioremap_nocache(0x%lx, 0x%lx) failed\n",
			node->name, mmio->mem.address, mmio->mem.size);
		return -EFAULT;
	}

	mmio->mem_cached = devm_memremap(&pdev->dev, mmio->mem.address,
					 mmio->mem.size, MEMREMAP_WB);
	if (IS_ERR(mmio->mem_cached)) {
		rc = PTR_ERR(mmio->mem_cached);
		dev_err(&pdev->dev, "%s memremap(0x%lx, 0x%lx) failed: %d\n",
			node->name, mmio->mem.address, mmio->mem.size, rc);
		return rc;
	}

	for (i = 0; (child = of_parse_phandle(node, "shmem", i)); i++) {
		struct coqoshv_mmio_shmem *shmem;

		shmem = devm_kzalloc(&pdev->dev, sizeof(*shmem), GFP_KERNEL);
		if (!shmem)
			return -ENOMEM;

		rc = of_address_to_resource(child, 0, &res);
		if (rc) {
			dev_err(&pdev->dev,
				"%s could not parse 'reg' property: %d\n",
				child->name, rc);
			return rc;
		}

		shmem->address = res.start;
		shmem->size = resource_size(&res);

		rc = of_property_read_u32(child, "shmem-id", &shmem->id);
		if (rc) {
			dev_err(&pdev->dev, "%s has no 'shmem-id' property.\n",
				child->name);
			return rc;
		}

		list_add(&shmem->list, &mmio->shmems);
	}

	if (!coqos_property_read_u32(node, "iommu-ep-tag", &tag))
		mmio->iommu_ep_tag = tag;

	list_add(&mmio->list, &guest->mmios);

	return 0;
}

static int coqoshv_parse_interrupts(struct device_node *parent,
				    struct device_node *node,
				    unsigned int index,
				    struct of_phandle_args *handle)
{
	unsigned int int_cells;
	unsigned int i;
	int rc;

	rc = of_property_read_u32(parent, "#interrupt-cells", &int_cells);
	if (rc)
		return rc;

	if (int_cells > MAX_PHANDLE_ARGS)
		return -EINVAL;

	handle->np = parent;
	handle->args_count = int_cells;

	for (i = 0; i < int_cells; i++) {
		rc = of_property_read_u32_index(node, "interrupts",
						index * int_cells + i,
						handle->args + i);
		if (rc)
			return rc;
	}

	return 0;
}

static int coqoshv_parse_opsy_devices(struct platform_device *pdev,
				      struct device_node *node)
{
	struct coqoshv_guest_dev *guest = dev_get_drvdata(&pdev->dev);
	unsigned int tag = COQOSHV_MMIO_TAG_GENERIC;
	unsigned int count = 1;
	unsigned int local_gate_id;
	struct of_phandle_args irq_handle;
	unsigned int irq_cell;
	struct resource mem;
	const __be32 *reg_value;
	unsigned long reg_address;
	unsigned int i;
	int rc;

	/*
	 * This is a typical node for coqos,coqos-virtio-devices
	 *
	 *     devices@67FFF0000 {
	 *         compatible = "coqos,coqos-virtio-devices";
	 *         reg = <0x6 0x7FFF0000 0xF000>;
	 *         interrupts = <0 120 4>;
	 *         coqos,local-gate-id = <91>;
	 *         coqos,irq-cell = <1>;
	 *         coqos,tag = <0>; // optional
	 *         coqos,count = <15>;
	 *     };
	 */

	coqos_property_read_u32(node, "tag", &tag);
	coqos_property_read_u32(node, "count", &count);

	rc = coqos_property_read_u32(node, "local-gate-id", &local_gate_id);
	if (rc) {
		dev_err(&pdev->dev,
			"%s has no 'coqos,local-gate-id' property.\n",
			node->name);
		return rc;
	}

	rc = coqoshv_parse_interrupts(pdev->dev.of_node, node, 0, &irq_handle);
	if (rc) {
		dev_err(&pdev->dev,
			"%s could not parse 'interrupts' property: %d\n",
			node->name, rc);
		return rc;
	}

	rc = coqos_property_read_u32(node, "irq-cell", &irq_cell);
	if (rc) {
		dev_err(&pdev->dev, "%s has no 'coqos,irq-cell' property.\n",
			node->name);
		return rc;
	}

	if (irq_cell >= irq_handle.args_count) {
		dev_err(&pdev->dev, "%s has wrong 'coqos,irq-cell' value %u\n",
			node->name, irq_cell);
		return -EINVAL;
	}

	rc = coqoshv_parse_reg(pdev, node, 0, &mem);
	if (rc)
		return rc;

	if (resource_size(&mem) < COQOS_VIRTIO_AREA_SIZE * count) {
		dev_err(&pdev->dev, "%s has wrong 'reg' size 0x%llx\n",
			node->name, resource_size(&mem));
		return -EINVAL;
	}

	/* Get 'reg' property raw value */
	reg_value = of_get_property(node, "reg", NULL);
	reg_address = mem.start;

	for (i = 0; i < count; i++) {
		struct coqoshv_mmio_dev *mmio;
		struct coqoshv_kernel_channel *chan;
		int irqnum;

		mmio = coqoshv_alloc_mmio(pdev, guest->mmio_next_id++,
					  reg_address, COQOS_VIRTIO_AREA_SIZE,
					  tag);
		if (!mmio)
			return -ENOMEM;

		mmio->mem_cached = devm_memremap(&pdev->dev, mmio->mem.address,
						 mmio->mem.size, MEMREMAP_WB);
		if (IS_ERR(mmio->mem_cached)) {
			rc = PTR_ERR(mmio->mem_cached);
			dev_err(&pdev->dev,
				"%s(%u) memremap(0x%lx) failed: %d\n",
				node->name, i, mmio->mem.address, rc);
			return rc;
		}

		rc = of_irq_parse_raw(reg_value, &irq_handle);
		if (rc)
			return rc;

		irqnum = irq_create_of_mapping(&irq_handle);
		if (!irqnum) {
			dev_err(&pdev->dev,
				"%s(%u) could not create IRQ mapping\n",
				node->name, i);
			return -EINVAL;
		}

		chan = coqoshv_alloc_channel(pdev, guest->channel_next_id++,
					     local_gate_id, 0, irqnum);
		if (!chan)
			return -ENOMEM;

		mmio->channel_id = chan->id;

		list_add(&mmio->list, &guest->mmios);
		list_add(&chan->list, &guest->channels);

		/* Prepare for the next device */
		if (tag != COQOSHV_MMIO_TAG_GENERIC)
			tag++;

		reg_address += COQOS_VIRTIO_AREA_SIZE;
		local_gate_id++;
		irq_handle.args[irq_cell]++;
	}

	return 0;
}

static int coqoshv_parse_opsy_shmem(struct platform_device *pdev,
				    struct device_node *node)
{
	struct coqoshv_guest_dev *guest = dev_get_drvdata(&pdev->dev);
	struct coqoshv_mmio_dev *mmio;
	unsigned int tag;
	unsigned int shm_id;
	int found = 0;
	unsigned int i;
	int rc;

	/*
	 * This is a typical node for coqos,shared-memory-region
	 *
	 *     virtio_shmem@4000000 {
	 *         compatible = "coqos,shared-memory-region";
	 *         reg = <0x0 0x4000000 0x10000>,
	 *               <0x0 0x5000000 0x30000>;
	 *         coqos,shmid = <0>;
	 *         coqos,tag = <9>;
	 *     };
	 *
	 * This defines 2 shared memory areas with shmid 0 and 1 for device with
	 * tag 9.
	 */

	rc = coqos_property_read_u32(node, "shmid", &shm_id);
	if (rc) {
		dev_err(&pdev->dev, "%s has no 'coqos,shmid' property.\n",
			node->name);
		return rc;
	}

	rc = coqos_property_read_u32(node, "tag", &tag);
	if (rc) {
		dev_err(&pdev->dev, "%s has no 'coqos,tag' property.\n",
			node->name);
		return rc;
	}

	list_for_each_entry(mmio, &guest->mmios, list)
		if (mmio->tag == tag) {
			found = 1;
			break;
		}

	if (!found) {
		dev_err(&pdev->dev, "%s has wrong device tag %u\n", node->name,
			tag);
		return -EINVAL;
	}

	for (i = 0;; i++) {
		struct coqoshv_mmio_shmem *shmem;
		struct resource mem;

		rc = coqoshv_parse_reg(pdev, node, i, &mem);
		if (rc)
			return rc;

		shmem = devm_kzalloc(&pdev->dev, sizeof(*shmem), GFP_KERNEL);
		if (!shmem)
			return -ENOMEM;

		shmem->address = mem.start;
		shmem->size = resource_size(&mem);
		shmem->id = shm_id + i;
		INIT_LIST_HEAD(&shmem->list);

		list_add(&shmem->list, &mmio->shmems);
	}

	return 0;
}

int coqoshv_dt_parse(struct platform_device *pdev)
{
	struct coqoshv_guest_dev *guest = dev_get_drvdata(&pdev->dev);
	struct coqoshv_mmio_dev *mmio;
	struct device_node *node;
	unsigned int i;

	if (coqos_property_read_u32(pdev->dev.of_node, "guest-id", &guest->id))
		guest->id = 0;

	/*
	 * The guest ID is used as a minor number to create the character device
	 * file. So the value must be in [0 .. 255] range.
	 */
	if (guest->id > 255) {
		dev_err(&pdev->dev, "%s has wrong guest-id %u\n",
			pdev->dev.of_node->name, guest->id);
		return -EINVAL;
	}

	dev_info(&pdev->dev, "parsing configuration for virtual guest %u\n",
		 guest->id);

	/* Get information about available memory regions */
	guest->nregions = 0;
	while (platform_get_resource(pdev, IORESOURCE_MEM, guest->nregions))
		guest->nregions++;

	guest->regions = devm_kcalloc(&pdev->dev, guest->nregions,
				      sizeof(*guest->regions), GFP_KERNEL);
	if (!guest->regions)
		return -ENOMEM;

	for (i = 0; i < guest->nregions; i++) {
		struct coqos_mem_region *region = &guest->regions[i];
		struct resource *mem;

		mem = platform_get_resource(pdev, IORESOURCE_MEM, i);
		region->address = mem->start;
		region->size = resource_size(mem);
		region->page_size = PAGE_SIZE;
		region->create_fd = coqos_mem_create_fd;
		region->close_fd = coqos_mem_close_fd;
	}

	if (of_property_read_bool(pdev->dev.of_node,
				  "coqos,unified-memory-region") ||
	    of_property_read_bool(pdev->dev.of_node,
				  "opsy,unified-memory-region")) {
		guest->use_unified_region = 1;

		if (coqos_iommu_set_unified_region(guest->iommu, guest->regions,
						   guest->nregions))
			return -ENOMEM;
	}

	/* Get information about child nodes */
	for_each_child_of_node(pdev->dev.of_node, node) {
		const char *compatible;
		int rc;

		rc = of_property_read_string(node, "compatible", &compatible);
		if (!rc) {
			if (!strcmp(compatible, "coqoshv,mmio"))
				rc = coqoshv_parse_mmio(pdev, node);
			else if (!strcmp(compatible,
					 "coqos,coqos-virtio-devices"))
				rc = coqoshv_parse_opsy_devices(pdev, node);
			else if (!strcmp(compatible,
					 "opsy,coqos-virtio-devices"))
				rc = coqoshv_parse_opsy_devices(pdev, node);
			else if (!strcmp(compatible,
					 "coqos,shared-memory-regions"))
				rc = coqoshv_parse_opsy_shmem(pdev, node);
			else if (!strcmp(compatible,
					 "opsy,shared-memory-regions"))
				rc = coqoshv_parse_opsy_shmem(pdev, node);
		} else if (node->name &&
			   !strncasecmp(node->name, "channel", 7)) {
			rc = coqoshv_parse_channel(pdev, node);
		}

		if (rc)
			return rc;
	}

	/* Bind MMIO devices to channels */
	list_for_each_entry(mmio, &guest->mmios, list) {
		mmio->channel = coqoshv_channel_find(guest, mmio->channel_id);
		if (!mmio->channel) {
			dev_err(&pdev->dev, "mmio%u has wrong channel id %u\n",
				mmio->id, mmio->channel_id);
			return -EINVAL;
		}
	}

	return 0;
}
