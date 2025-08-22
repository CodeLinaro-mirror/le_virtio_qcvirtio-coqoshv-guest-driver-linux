/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include "coqos-mem-priv.h"

#include <linux/file.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/mount.h>
#include <uapi/linux/magic.h> /* ANON_INODE_FS_MAGIC */

#if KERNEL_VERSION(5, 3, 0) > LINUX_VERSION_CODE
static inline struct file *alloc_file_pseudo(struct inode *inode,
					     struct vfsmount *mnt,
					     const char *name, int flags,
					     const struct file_operations *fops)
{
	struct qstr this = QSTR_INIT(name, strlen(name));
	struct path path;
	struct file *file;

	path.dentry = d_alloc_pseudo(mnt->mnt_sb, &this);
	if (!path.dentry)
		return ERR_PTR(-ENOMEM);

	path.mnt = mntget(mnt);

	d_instantiate(path.dentry, inode);

	file = alloc_file(&path, OPEN_FMODE(flags), fops);
	if (IS_ERR(file))
		path_put(&path);

	return file;
}
#else
#include <linux/pseudo_fs.h>
#endif

static struct vfsmount *coqos_mem_vfs_root;

static struct file *coqos_mem_getfile(struct coqos_mem_data *data)
{
	struct inode *inode;
	struct file *file;

	/* When the file get released, the reference count of the owner will get
	 * reduced. Hence increment the reference count of the owner.
	 */
	if (!try_module_get(THIS_MODULE))
		return ERR_PTR(-ENOENT);

	inode = alloc_anon_inode(coqos_mem_vfs_root->mnt_sb);
	if (IS_ERR(inode)) {
		file = ERR_CAST(inode);
		goto on_failure;
	}

	i_size_write(inode, data->region->size);
	inode_set_bytes(inode, data->region->size);

	file = alloc_file_pseudo(inode, coqos_mem_vfs_root, "coqos-mem-file",
				 O_RDWR, &coqos_mem_file_ops);
	if (IS_ERR(file)) {
		iput(inode);
		goto on_failure;
	}

	file->f_mode |= FMODE_LSEEK;
	file->f_flags = O_RDWR;
	file->private_data = data;

	return file;

on_failure:
	module_put(THIS_MODULE);

	return file;
}

static int prepend(char **buffer, int *buflen, const char *str, int namelen)
{
	// will overflow
	if (*buflen < namelen)
		return -ENAMETOOLONG;

	*buflen -= namelen;
	*buffer -= namelen;
	memcpy(*buffer, str, namelen);
	return 0;
}

/* simple_dname() is not exported */
static char *coqos_mem_simple_dname(struct dentry *dentry, char *buffer,
				    int buflen)
{
	char *end = buffer + buflen;
	/* these dentries are never renamed, so d_lock is not needed */
	if (prepend(&end, &buflen, " (deleted)", 11) ||
	    prepend(&end, &buflen, dentry->d_name.name, dentry->d_name.len) ||
	    prepend(&end, &buflen, "/", 1))
		end = ERR_PTR(-ENAMETOOLONG);
	return end;
}

static const struct dentry_operations coqos_mem_vfs_dentry_ops = {
	.d_dname = coqos_mem_simple_dname,
};

#if KERNEL_VERSION(5, 3, 0) > LINUX_VERSION_CODE
static struct dentry *coqos_mem_mount(struct file_system_type *fs_type,
				      int flags, const char *dev_name,
				      void *data)
{
	return mount_pseudo(fs_type, "coqos-mem-inode:", NULL,
			    &coqos_mem_vfs_dentry_ops, ANON_INODE_FS_MAGIC);
}
#else
static int coqos_mem_init_fs_context(struct fs_context *fc)
{
	struct pseudo_fs_context *ctx = init_pseudo(fc, ANON_INODE_FS_MAGIC);

	if (!ctx)
		return -ENOMEM;

	ctx->dops = &coqos_mem_vfs_dentry_ops;

	return 0;
}
#endif

static struct file_system_type coqos_mem_fs_type = {
	.name = "coqos-mem",
#if KERNEL_VERSION(5, 3, 0) > LINUX_VERSION_CODE
	.mount = coqos_mem_mount,
#else
	.init_fs_context = coqos_mem_init_fs_context,
#endif
	.kill_sb = kill_anon_super,
};

int coqos_mem_create_fd(struct coqos_mem_region *region,
			struct coqos_iommu_ep *ep, struct coqos_mem_fd *fd)
{
	struct coqos_mem_data *data;
	int rc;

	if (!region || !ep)
		return -EINVAL;

	data = coqos_mem_data_alloc(region, ep);
	if (!data)
		return -ENOMEM;

	fd->file = coqos_mem_getfile(data);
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

void coqos_mem_close_fd(struct coqos_mem_region *region,
			struct coqos_mem_fd *fd)
{
	put_unused_fd(fd->fd);

	fput(fd->file);
}

int coqos_mem_init(void)
{
	coqos_mem_vfs_root = kern_mount(&coqos_mem_fs_type);
	if (IS_ERR(coqos_mem_vfs_root))
		return PTR_ERR(coqos_mem_vfs_root);

	return 0;
}

void coqos_mem_exit(void)
{
	kern_unmount(coqos_mem_vfs_root);
}
