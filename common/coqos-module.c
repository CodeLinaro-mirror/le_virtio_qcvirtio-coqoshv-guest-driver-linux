/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include <common/coqos-module.h>

#include "coqos-cdev-priv.h"
#include "coqos-efd-priv.h"
#include "coqos-mem-priv.h"

int coqos_common_init(void)
{
	int rc;

	rc = coqos_cdev_init();
	if (rc)
		return rc;

	rc = coqos_mem_init();
	if (rc)
		goto on_mem_failure;

	rc = coqos_efd_init();
	if (rc)
		goto on_efd_failure;

	return 0;

on_efd_failure:
	coqos_mem_exit();
on_mem_failure:
	coqos_cdev_exit();

	return rc;
}

void coqos_common_exit(void)
{
	coqos_efd_exit();
	coqos_mem_exit();
	coqos_cdev_exit();
}
