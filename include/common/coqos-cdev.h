/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#ifndef COQOS_CDEV_H
#define COQOS_CDEV_H

#include <linux/fs.h>
#include <linux/sysfs.h>

struct coqos_cdev;

/**
 * coqos_cdev_create() - Create a character device for the virtual guest.
 * @guest_id: Virtual guest ID.
 * @fops: Device file operations.
 * @private_data: Module private data (can be NULL).
 * @groups: Device attributes (can be NULL).
 *
 * Context: Any context that permits to sleep.
 * Return: Device on success, ERR_PTR(-errno) on failure.
 */
struct coqos_cdev *coqos_cdev_create(int guest_id,
				     const struct file_operations *fops,
				     void *private_data,
				     const struct attribute_group **groups);

/**
 * coqos_cdev_remove() - Remove the previously created character device.
 * @cdev: Character device.
 *
 * Context: Any context that permits to sleep.
 */
void coqos_cdev_remove(struct coqos_cdev *cdev);

/**
 * coqos_cdev_private_data() - Retrieve module private data.
 * @inode: Device file inode.
 *
 * Context: Any context.
 */
void *coqos_cdev_private_data(struct inode *inode);

#endif /* COQOS_CDEV_H */
