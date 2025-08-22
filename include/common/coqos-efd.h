/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#ifndef COQOS_EFD_H
#define COQOS_EFD_H

#include <linux/eventfd.h>
#include <linux/poll.h>
#include <linux/version.h>

/**
 * struct coqos_efd - COQOS eventfd object.
 * @efdctx: eventfd kernel context.
 * @table: File descriptor polling table.
 * @bound: Indicates whether the object is bound to eventfd (0: no, 1: yes).
 * @wait: Entry in the waiting queue for polling.
 * @wakeup_work: Сustom worker for EPOLLIN.
 * @wakeup: Custom handler function for EPOLLIN.
 * @release_work: Сustom worker for EPOLLHUP.
 * @release: Custom handler function for EPOLLHUP.
 *
 * COQOS eventfd object must be initialized in one of two modes:
 *
 *   CALL (user -> kernel space notifications)
 *     In this mode, the driver must provide a handler function to be called
 *     when EPOLLIN occurs. This function can be called either in an external
 *     worker (if the function may sleep), or directly. See available API below.
 *
 *   KICK (kernel -> user space notifications)
 *     In this mode, only the coqos_efd_signal() is available for the object,
 *     which can be called from an interrupt handler, etc.
 *
 * For all (both CALL and KICK) objects, EPOLLHUP event (closing the file
 * descriptor in user space) is automatically tracked. This schedules
 * @release_work, which unbinds the object from the file descriptor and releases
 * eventfd context. If necessary, the driver can also specify a custom @release
 * function, which will be called from this worker:
 *
 *     struct coqos_efd efd;
 *
 *     coqos_efd_init_xxx(&efd, ...);
 *     efd.release = my_release_fn;
 *
 * It's safe to kfree() both the COQOS eventfd object itself and/or any
 * resources allocated to it within the @release.
 */
struct coqos_efd {
	struct eventfd_ctx *efdctx;
	poll_table table;
	unsigned int bound;
#if KERNEL_VERSION(4, 12, 0) > LINUX_VERSION_CODE
	wait_queue_t wait;
#else
	wait_queue_entry_t wait;
#endif
	struct work_struct wakeup_work;
	void (*wakeup)(struct coqos_efd *cefd);
	struct work_struct release_work;
	void (*release)(struct coqos_efd *cefd);
};

/**
 * coqos_efd_init_call_fn() - Initialization of CALL eventfd to directly call
 *                            the handler function.
 * @cefd: CALL eventfd.
 * @fn: Custom handler function.
 *
 * Context: Any context.
 */
void coqos_efd_init_call_fn(struct coqos_efd *cefd,
			    void (*fn)(struct coqos_efd *cefd));

/**
 * coqos_efd_init_call_work() - Initialization of CALL eventfd to call the
 *                              handler function from the worker.
 * @cefd: CALL eventfd.
 * @fn: Custom handler function.
 *
 * Context: Any context.
 */
void coqos_efd_init_call_work(struct coqos_efd *cefd,
			      void (*fn)(struct coqos_efd *cefd));

/**
 * coqos_efd_init_kick() - Initialization of KICK eventfd.
 * @cefd: KICK eventfd.
 *
 * Context: Any context.
 */
void coqos_efd_init_kick(struct coqos_efd *cefd);

/**
 * coqos_efd_bind() - Bind the COQOS eventfd object to a file descriptor.
 * @cefd: CALL/KICK eventfd.
 * @fd: File descriptor (created by calling eventfd()).
 *
 * Context: Any context.
 * Return: 0 on success, -errno on failure.
 */
int coqos_efd_bind(struct coqos_efd *cefd, int fd);

/**
 * coqos_efd_unbind() - Unbind the COQOS eventfd object from a file descriptor.
 * @cefd: CALL/KICK eventfd.
 *
 * Context: Any context that permits to sleep.
 */
void coqos_efd_unbind(struct coqos_efd *cefd);

/**
 * coqos_efd_signal() - Send notification to user space via KICK eventfd.
 * @cefd: KICK eventfd.
 *
 * Context: Any context.
 */
void coqos_efd_signal(struct coqos_efd *cefd);

#endif /* COQOS_EFD_H */
