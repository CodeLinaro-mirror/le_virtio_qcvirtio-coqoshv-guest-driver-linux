/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include <linux/file.h>
#include <linux/module.h>
#include <common/coqos-efd.h>

#include "coqos-efd-priv.h"

#if KERNEL_VERSION(4, 18, 0) > LINUX_VERSION_CODE

#if KERNEL_VERSION(4, 15, 0) > LINUX_VERSION_CODE
typedef unsigned __bitwise __poll_t;

#define poll_to_key(m) ((void *)(__force uintptr_t)(__poll_t)(m))
#define key_to_poll(m) ((__force __poll_t)(uintptr_t)(void *)(m))

#if KERNEL_VERSION(4, 11, 0) > LINUX_VERSION_CODE
#define EPOLLIN (__force __poll_t)0x00000001
#define EPOLLPRI (__force __poll_t)0x00000002
#define EPOLLOUT (__force __poll_t)0x00000004
#define EPOLLERR (__force __poll_t)0x00000008
#define EPOLLHUP (__force __poll_t)0x00000010
#define EPOLLNVAL (__force __poll_t)0x00000020
#define EPOLLRDNORM (__force __poll_t)0x00000040
#define EPOLLRDBAND (__force __poll_t)0x00000080
#define EPOLLWRNORM (__force __poll_t)0x00000100
#define EPOLLWRBAND (__force __poll_t)0x00000200
#define EPOLLMSG (__force __poll_t)0x00000400
#define EPOLLRDHUP (__force __poll_t)0x00002000
#else
#include <uapi/linux/eventpoll.h>
#endif /* 4.11.0 */

#endif /* 4.15.0 */

static inline __poll_t vfs_poll(struct file *file, struct poll_table_struct *pt)
{
	if (unlikely(!file->f_op->poll))
		return DEFAULT_POLLMASK;
	return file->f_op->poll(file, pt);
}

#endif /* 4.18.0 */

/*
 * Implement a similar approach to managing eventfd, as in irqfd:
 *   drivers/vfio/virqfd.c
 */
static struct workqueue_struct *release_wq;
static DEFINE_SPINLOCK(release_wq_lock);

static void coqos_efd_proc_fn(struct file *file, wait_queue_head_t *wqh,
			      poll_table *table)
{
	struct coqos_efd *cefd = container_of(table, struct coqos_efd, table);

	add_wait_queue(wqh, &cefd->wait);
}

static inline void coqos_efd_schedule_work(struct coqos_efd *cefd)
{
	if (cefd->wakeup_work.func)
		schedule_work(&cefd->wakeup_work);
	else if (cefd->wakeup)
		cefd->wakeup(cefd);
}

#if KERNEL_VERSION(4, 12, 0) > LINUX_VERSION_CODE
static int coqos_efd_poll_fn(wait_queue_t *wait, unsigned mode, int sync,
			     void *key)
#else
static int coqos_efd_poll_fn(wait_queue_entry_t *wait, unsigned mode, int sync,
			     void *key)
#endif
{
	struct coqos_efd *cefd = container_of(wait, struct coqos_efd, wait);
	__poll_t mask = key_to_poll(key);

	if (mask & EPOLLIN) {
#if KERNEL_VERSION(5, 10, 0) <= LINUX_VERSION_CODE
		/*
		 * The eventfd_ctx_do_read() simply resets the current value of
		 * the internal counter, helping to avoid overflows and other
		 * unwanted side effects.
		 *
		 * Prior to kernel version 5.10, this function was internal, and
		 * eventfd_ctx_read() was available (exported) instead. The
		 * problem with the latter is that it takes the eventfd context
		 * lock that is already held at the time the handler function is
		 * called (which we're in right now). This allowed
		 * eventfd_ctx_read() to be called only from an external worker,
		 * which was found to be impractical. As a result, this function
		 * was kicked out, and eventfd_ctx_do_read() was exported
		 * instead.
		 */
/*
 * Fix COQOS-17147 (I.MX8) and COQOS-17320 (Samsung Exynos)
 * - code commented out below causes a kernel hang on mentioned targets
 * - worked fine on other targets.
 * - precise root cause not yet identified
*/
/*
		u64 cnt;
		eventfd_ctx_do_read(cefd->efdctx, &cnt);
*/
#endif
		coqos_efd_schedule_work(cefd);
	}

	if (mask & EPOLLHUP) {
		unsigned long flags;

		spin_lock_irqsave(&release_wq_lock, flags);
		if (cefd->bound) {
			cefd->bound = 0;
			queue_work(release_wq, &cefd->release_work);
		}
		spin_unlock_irqrestore(&release_wq_lock, flags);
	}

	return 0;
}

static void coqos_efd_wakeup_fn(struct work_struct *work)
{
	struct coqos_efd *cefd =
		container_of(work, struct coqos_efd, wakeup_work);

	cefd->wakeup(cefd);
}

static void coqos_efd_release_fn(struct work_struct *work)
{
	struct coqos_efd *cefd =
		container_of(work, struct coqos_efd, release_work);
	u64 cnt;

	eventfd_ctx_remove_wait_queue(cefd->efdctx, &cefd->wait, &cnt);

	if (cefd->wakeup_work.func)
		flush_work(&cefd->wakeup_work);

	eventfd_ctx_put(cefd->efdctx);
	cefd->efdctx = NULL;

	if (cefd->release)
		cefd->release(cefd);

	/* Symmetrical to coqos_efd_bind() */
	module_put(THIS_MODULE);
}

static void coqos_efd_common_init(struct coqos_efd *cefd)
{
	memset(cefd, 0, sizeof(*cefd));
	init_poll_funcptr(&cefd->table, coqos_efd_proc_fn);
	init_waitqueue_func_entry(&cefd->wait, coqos_efd_poll_fn);
	INIT_WORK(&cefd->release_work, coqos_efd_release_fn);
}

void coqos_efd_init_call_fn(struct coqos_efd *cefd,
			    void (*fn)(struct coqos_efd *cefd))
{
	coqos_efd_common_init(cefd);
	cefd->wakeup = fn;
}

void coqos_efd_init_call_work(struct coqos_efd *cefd,
			      void (*fn)(struct coqos_efd *cefd))
{
	coqos_efd_init_call_fn(cefd, fn);
	INIT_WORK(&cefd->wakeup_work, coqos_efd_wakeup_fn);
}

void coqos_efd_init_kick(struct coqos_efd *cefd)
{
	coqos_efd_common_init(cefd);
}

int coqos_efd_bind(struct coqos_efd *cefd, int fd)
{
	struct fd efd;
	__poll_t mask;
	unsigned long flags;
	int rc = 0;

	/* Symmetrical to coqos_efd_release_fn() */
	if (!try_module_get(THIS_MODULE))
		return -ENODEV;

	efd = fdget(fd);
	if (!efd.file) {
		rc = -EBADF;
		goto on_fd_failure;
	}

	cefd->efdctx = eventfd_ctx_fileget(efd.file);
	if (IS_ERR(cefd->efdctx)) { /* not eventfd */
		rc = PTR_ERR(cefd->efdctx);
		goto on_ctx_failure;
	}

	spin_lock_irqsave(&release_wq_lock, flags);
	if (!cefd->bound)
		cefd->bound = 1;
	else
		rc = -EBUSY;
	spin_unlock_irqrestore(&release_wq_lock, flags);
	if (rc)
		goto on_failure;

	/*
	 * Check if there was an event already pending on the eventfd before we
	 * registered and trigger it as if we didn't miss it.
	 */
	mask = vfs_poll(efd.file, &cefd->table);
	if (mask & EPOLLIN)
		coqos_efd_schedule_work(cefd);

	fdput(efd);

	return 0;

on_failure:
	eventfd_ctx_put(cefd->efdctx);
	cefd->efdctx = NULL;
on_ctx_failure:
	fdput(efd);
on_fd_failure:
	module_put(THIS_MODULE);

	return rc;
}

void coqos_efd_unbind(struct coqos_efd *cefd)
{
	unsigned long flags;

	if (IS_ERR_OR_NULL(cefd->efdctx))
		return;

	spin_lock_irqsave(&release_wq_lock, flags);
	if (cefd->bound) {
		cefd->bound = 0;
		queue_work(release_wq, &cefd->release_work);
	}
	spin_unlock_irqrestore(&release_wq_lock, flags);

	flush_workqueue(release_wq);
}

void coqos_efd_signal(struct coqos_efd *cefd)
{
	if (cefd->efdctx)
		eventfd_signal(cefd->efdctx, 1);
}

int coqos_efd_init(void)
{
	release_wq = create_singlethread_workqueue("coqos-efd-release");
	if (!release_wq)
		return -ENOMEM;

	return 0;
}

void coqos_efd_exit(void)
{
	destroy_workqueue(release_wq);
}
