/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include "coqoshv.h"

#include <linux/device.h>

/*
 * Files can be found under /sys/devices/virtual/coqoshv/coqoshvN directories!
 */

static ssize_t mmio_show(struct device *device, struct device_attribute *attr,
			 char *buffer)
{
	struct coqoshv_guest_dev *guest = dev_get_drvdata(device);
	struct coqoshv_mmio_dev *mmio;
	ssize_t result = 0;

	list_for_each_entry(mmio, &guest->mmios, list) {
		int nbytes;

		nbytes = sprintf(buffer, "%016lx %04zx %u %u %u\n",
				 mmio->mem.address, mmio->mem.size,
				 mmio->channel_id, mmio->tag,
				 mmio->filep ? 1 : 0);

		buffer += nbytes;
		result += nbytes;
	}

	return result;
}
static DEVICE_ATTR_RO(mmio);

static ssize_t channels_show(struct device *device,
			     struct device_attribute *attr, char *buffer)
{
	struct coqoshv_guest_dev *guest = dev_get_drvdata(device);
	struct coqoshv_kernel_channel *channel;
	size_t result = 0;

	list_for_each_entry(channel, &guest->channels, list) {
		int nbytes;

		nbytes = sprintf(buffer, "%u %u %u %u\n", channel->id,
				 channel->gate_id, channel->irqnum,
				 channel->fake_mmio_gate_id);

		buffer += nbytes;
		result += nbytes;
	}

	return result;
}
static DEVICE_ATTR_RO(channels);

static struct attribute *guest_sysfs_entries[] = { &dev_attr_mmio.attr,
						   &dev_attr_channels.attr,
						   NULL };

static const struct attribute_group guest_attribute_group = {
	.name = NULL,
	.attrs = guest_sysfs_entries,
};

const struct attribute_group *coqoshv_groups[] = { &guest_attribute_group,
						   NULL };
