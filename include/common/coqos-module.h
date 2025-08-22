/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#ifndef COQOS_MODULE_H
#define COQOS_MODULE_H

/**
 * coqos_common_init() - Initialization of the common part of the module.
 *
 * If the module uses the common part, then this function must be called first
 * in the corresponding module init() function.
 *
 * Context: Any context that permits to sleep.
 * Return: 0 on success, -errno on failure.
 */
int coqos_common_init(void);

/**
 * coqos_common_exit() - Shutting down the common part of the module.
 *
 * If the module uses the common part, then this function must be called last
 * in the corresponding module exit() function.
 *
 * Context: Any context that permits to sleep.
 */
void coqos_common_exit(void);

#endif /* COQOS_MODULE_H */
