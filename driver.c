/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include "coqoshv.h"

#include <common/coqos-module.h>
#include <linux/module.h>

static int coqoshv_guest_id;

static int coqoshv_probe(struct platform_device *pdev)
{
	struct coqoshv_guest_dev *guest;
	int rc;

	guest = devm_kzalloc(&pdev->dev, sizeof(*guest), GFP_KERNEL);
	if (!guest)
		return -ENOMEM;

	guest->iommu = coqos_iommu_create();
	if (!guest->iommu)
		return -ENOMEM;

	/*
	 * Maintaining backward compatibility with the old ID assignment logic.
	 * If nodes in the device tree contain the 'coqos,guest-id' field, this
	 * value will be overridden when the configuration is parsed.
	 *
	 * The use-case project must use either the old or the new logic,
	 * mixing is not allowed.
	 */
	guest->id = coqoshv_guest_id++;
	mutex_init(&guest->mmio_lock);
	INIT_LIST_HEAD(&guest->mmios);
	INIT_LIST_HEAD(&guest->channels);
	guest->pdev = pdev;

	dev_set_drvdata(&pdev->dev, guest);

	rc = coqoshv_dt_parse(pdev);
	if (rc)
		goto on_failure;

	guest->cdev = coqos_cdev_create(guest->id, &coqoshv_cdev_fops, guest,
					coqoshv_groups);
	if (IS_ERR(guest->cdev)) {
		rc = PTR_ERR(guest->cdev);
		goto on_failure;
	}

	return 0;

on_failure:
	coqos_iommu_destroy(guest->iommu);

	return rc;
}

static int coqoshv_remove(struct platform_device *pdev)
{
	struct coqoshv_guest_dev *guest =
		(struct coqoshv_guest_dev *)dev_get_drvdata(&pdev->dev);

	if (!guest)
		return 0;

	if (guest->cdev)
		coqos_cdev_remove(guest->cdev);

	if (guest->iommu)
		coqos_iommu_destroy(guest->iommu);

	dev_set_drvdata(&pdev->dev, NULL);

	coqoshv_guest_id--;

	return 0;
}

static const struct of_device_id coqoshv_dt_ids[] = {
	{
		.compatible = "coqoshv,guest",
	},
	{
		.compatible = "coqos,guest",
	},
	{
		.compatible = "opsy,guest",
	},
	{}
};
MODULE_DEVICE_TABLE(of, coqoshv_dt_ids);

static struct platform_driver coqoshv_driver = {
	.probe    = coqoshv_probe,
	.remove   = coqoshv_remove,
	.driver = {
		.name = "coqoshv_guest",
		.of_match_table = coqoshv_dt_ids,
		.owner = THIS_MODULE,
	},
};

static int __init coqoshv_init(void)
{
	int rc;

	pr_info("version " DRIVER_VERSION "\n");

	rc = coqos_common_init();
	if (rc)
		return rc;

	rc = platform_driver_register(&coqoshv_driver);
	if (rc)
		coqos_common_exit();

	return rc;
}
module_init(coqoshv_init);

static void __exit coqoshv_exit(void)
{
	platform_driver_unregister(&coqoshv_driver);

	coqos_common_exit();
}
module_exit(coqoshv_exit);

MODULE_ALIAS("platform:coqoshv");
MODULE_AUTHOR("OpenSynergy GmbH");
MODULE_DESCRIPTION("OpenSynergy COQOSHV support");
MODULE_LICENSE("GPL");
MODULE_VERSION(DRIVER_VERSION);
