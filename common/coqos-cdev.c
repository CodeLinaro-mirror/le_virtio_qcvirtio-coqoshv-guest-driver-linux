/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/slab.h>
#include <common/coqos-cdev.h>

#include "coqos-cdev-priv.h"

#define COQOS_CDEV_NAME "coqoshv"

/**
 * struct coqos_cdev - COQOS character device.
 * @dev: Device object in the kernel device tree.
 * @cdev: Kernel character device object.
 * @private_data: Module private data.
 */
struct coqos_cdev {
	struct device *dev;
	struct cdev cdev;
	void *private_data;
};

static struct class *coqos_cdev_class;
static int coqos_cdev_major = -1;

struct coqos_cdev *coqos_cdev_create(int guest_id,
				     const struct file_operations *fops,
				     void *private_data,
				     const struct attribute_group **groups)
{
	dev_t dev = MKDEV(coqos_cdev_major, guest_id);
	struct coqos_cdev *cdev;
	int rc;

	cdev = kzalloc(sizeof(*cdev), GFP_KERNEL);
	if (!cdev)
		return ERR_PTR(-ENOMEM);

	cdev_init(&cdev->cdev, fops);
	cdev->cdev.owner = fops->owner;
	cdev->private_data = private_data;

	rc = cdev_add(&cdev->cdev, dev, 1);
	if (rc) {
		cdev->cdev.owner = NULL; /* = failed */
		goto on_failure;
	}

	cdev->dev = device_create_with_groups(coqos_cdev_class, NULL, dev,
					      private_data, groups,
					      COQOS_CDEV_NAME "%d", guest_id);
	if (IS_ERR(cdev->dev)) {
		rc = PTR_ERR(cdev->dev);
		cdev->dev = NULL; /* = failed */
		goto on_failure;
	}

	pr_info("cdev: " COQOS_CDEV_NAME "%d\n", guest_id);

	return cdev;

on_failure:
	coqos_cdev_remove(cdev);

	pr_err("cdev: failed to create " COQOS_CDEV_NAME "%d: %d\n", guest_id,
	       rc);

	return ERR_PTR(rc);
}

void coqos_cdev_remove(struct coqos_cdev *cdev)
{
	if (cdev->dev)
		device_del(cdev->dev);

	if (cdev->cdev.owner) {
		/*
		 * NOTE: This guarantees that cdev device will no longer be able
		 * to be opened, however any cdevs already open will remain and
		 * their fops will still be callable even after cdev_del returns.
		 */
		cdev_del(&cdev->cdev);
	}

	kfree(cdev);
}

void *coqos_cdev_private_data(struct inode *inode)
{
	struct coqos_cdev *cdev =
		container_of(inode->i_cdev, struct coqos_cdev, cdev);

	return cdev->private_data;
}

int coqos_cdev_init(void)
{
	dev_t dev;
	int rc;

	coqos_cdev_class = class_create(THIS_MODULE, COQOS_CDEV_NAME);
	if (IS_ERR(coqos_cdev_class))
		return PTR_ERR(coqos_cdev_class);

	rc = alloc_chrdev_region(&dev, 0, MINORMASK, COQOS_CDEV_NAME);
	if (rc)
		return rc;

	coqos_cdev_major = MAJOR(dev);

	return 0;
}

void coqos_cdev_exit(void)
{
	if (coqos_cdev_major != -1)
		unregister_chrdev_region(MKDEV(coqos_cdev_major, 0), MINORMASK);
	if (coqos_cdev_class)
		class_destroy(coqos_cdev_class);
}
