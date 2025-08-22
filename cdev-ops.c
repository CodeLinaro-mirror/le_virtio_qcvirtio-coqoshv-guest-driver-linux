/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include "coqoshv.h"

#include <linux/mm.h>
#include <linux/slab.h>

/**
 * struct cdev_file - Private data of the /dev/coqoshvX file.
 * @guest: Virtual guest.
 * @mmio: MMIO device.
 * @ep: IOMMU endpoint corresponding to @mmio device.
 */
struct cdev_file {
	struct coqoshv_guest_dev *guest;
	struct coqoshv_mmio_dev *mmio;
	struct coqos_iommu_ep *ep;
};

static long cdev_ioctl_mmio_cap(struct cdev_file *cfile,
				struct coqoshv_mmiocap __user *ummiocap,
				struct file *file)
{
	struct coqoshv_guest_dev *guest = cfile->guest;
	struct coqoshv_mmiocap mmiocap;
	struct coqoshv_mmio_dev *mmio;
	unsigned int tag;
	long rc;

	if (copy_from_user(&mmiocap, ummiocap, sizeof(mmiocap)))
		return -EFAULT;

	if (mmiocap.flags & ~COQOSHV_MMIOCAP_SUPPORTED_FLAGS)
		return -EINVAL; /* Unsupported flags are set */

	if (mmiocap.flags & COQOSHV_MMIOCAP_TAGGED)
		tag = mmiocap.tag;
	else
		tag = COQOSHV_MMIO_TAG_GENERIC;

	/* It's necessary to synchronize access to the mmio->filep fields. */
	mutex_lock(&guest->mmio_lock);
	/* NOTE
	 * Some old FAKE MMIO use-cases rely both on the order in which MMIO
	 * devices are defined in the DTS file, and on subsequent scanning of
	 * the list in reverse order when requesting devices with the same tag
	 * (for example, for the case of running multiple coqos-virtio-blk
	 * instances).
	 */
	list_for_each_entry_reverse(mmio, &guest->mmios, list) {
		if (!mmio->filep && mmio->tag == tag) {
			mmiocap.id = mmio->id;
			mmiocap.chanid = mmio->channel_id;
			mmiocap.mmap_size = mmio->mem.size;
			mmiocap.gate_id = mmio->channel->fake_mmio_gate_id;

			if (copy_to_user(ummiocap, &mmiocap,
					 sizeof(*ummiocap))) {
				rc = -EFAULT;
			} else {
				cfile->mmio = mmio;
				mmio->filep = file;
				rc = 0; /* success */
			}

			goto on_finish;
		}
	}
	rc = -ENODEV;
on_finish:
	mutex_unlock(&guest->mmio_lock);

	if (!rc) {
		if (mmio->iommu_ep_tag != COQOSHV_MMIO_TAG_GENERIC)
			coqos_iommu_ep_set_id(cfile->ep, mmio->iommu_ep_tag);
		else
			coqos_iommu_ep_set_id(cfile->ep, mmio->tag);

		if (guest->use_unified_region)
			coqos_iommu_ep_use_unified_region(cfile->ep);
	}

	return rc;
}

static long cdev_ioctl_mmio_shmem(struct cdev_file *cfile,
				  struct coqoshv_shmem __user *ushmem)
{
	struct coqoshv_mmio_dev *mmio = cfile->mmio;
	struct coqoshv_shmem shmem;
	struct coqoshv_mmio_shmem *mmio_shmem;
	unsigned int i = 0, n = 0;

	if (copy_from_user(&shmem, ushmem, sizeof(shmem)))
		return -EFAULT;

	list_for_each_entry(mmio_shmem, &mmio->shmems, list)
		n++;

	if (!shmem.count) {
		shmem.count = n;
	} else {
		struct shmem_entry __user *infos =
			(void __user *)shmem.shm_buff;
		struct shmem_entry info;

		if (shmem.count > n)
			return -ENODEV;

		memset(&info, 0, sizeof(info));

		list_for_each_entry(mmio_shmem, &mmio->shmems, list) {
			if (i < shmem.count) {
				info.addr = mmio_shmem->address;
				info.len = mmio_shmem->size;
				info.shmid = mmio_shmem->id;

				if (copy_to_user(&infos[i++], &info,
						 sizeof(info)))
					return -EFAULT;
			} else {
				break;
			}
		}
	}

	if (copy_to_user(ushmem, &shmem, sizeof(*ushmem)))
		return -EFAULT;

	return 0;
}

static long cdev_ioctl_mmio_fd(struct cdev_file *cfile,
			       struct coqoshv_mmiofd __user *ummiofd)
{
	struct coqos_mem_region *mem = &cfile->mmio->mem;
	struct coqoshv_mmiofd mmiofd;
	struct coqos_mem_fd fd;
	long rc;

	if (!mem->create_fd || !mem->close_fd)
		return -EPERM;

	if (copy_from_user(&mmiofd, ummiofd, sizeof(mmiofd)))
		return -EFAULT;

	if (mmiofd.flags & O_DSYNC)
		mem->vm_flags = COQOS_VM_F_IO | COQOS_VM_F_NC;
	else
		mem->vm_flags = COQOS_VM_F_IO;

	fd.flags = mmiofd.flags;

	rc = mem->create_fd(mem, cfile->ep, &fd);
	if (rc)
		return rc;

	return fd.fd;
}

static long cdev_ioctl_module_id(struct cdev_file *cfile,
				 struct coqoshv_id __user *uid)
{
	struct coqoshv_guest_dev *guest = cfile->guest;
	struct coqoshv_id id;
	u64 features = 0;

	if (copy_from_user(&id, uid, sizeof(id)))
		return -EFAULT;

	if (strscpy(id.version, DRIVER_VERSION, COQOSHV_MAX_GUEST_VERSION)) {
		/* get rid of gcc warning */
	}

	if (guest->use_unified_region)
		features |= COQOSHV_F_UNIFIED_MEMORY_REGION;

	id.features &= features;

	if (copy_to_user(uid, &id, sizeof(*uid)))
		return -EFAULT;

	return 0;
}

static long
coqoshv_update_stm_config(struct coqoshv_trace_stm_update __user *ucfg)
{
	struct coqoshv_trace_stm_update cfg;

	if (copy_from_user(&cfg, ucfg, sizeof(cfg)))
		return -EFAULT;

	//TODO: EAGAIN
	if (COQOSHV_EC_OK != coqoshv_update_stm_trigger(&cfg))
		return -EFAULT;

	if (copy_to_user(ucfg, &cfg, sizeof(*ucfg)))
		return -EFAULT;

	return 0;
}

static long cdev_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct cdev_file *cfile = file->private_data;
	struct coqoshv_guest_dev *guest = cfile->guest;
	void __user *argp = (void __user *)arg;
	long rc;

	switch (cmd) {
	case COQOSHV_BINDCHANNEL:
		rc = coqoshv_channel_bind(guest, cfile->mmio, argp);
		break;
	case COQOSHV_MEMREGION:
	case COQOSHV_CREATEDMABUF:
	case COQOSHV_IOMMU_ATTACH:
	case COQOSHV_IOMMU_DETACH:
	case COQOSHV_IOMMU_MAP:
	case COQOSHV_IOMMU_UNMAP:
	case COQOSHV_IOMMU_IOVA2VA:
	case COQOSHV_IOMMU_DEV_VA:
	case COQOSHV_IOMMU_RESET:
		rc = coqos_mem_ioctl(guest->iommu, cfile->ep, guest->regions,
				     guest->nregions, cmd, arg);
		break;
	case COQOSHV_VIRTIOMMIOCAP:
		rc = cdev_ioctl_mmio_cap(cfile, argp, file);
		break;
	case COQOSHV_ADDIOFD:
		rc = coqoshv_channel_io_bind(cfile->mmio, argp);
		break;
	case COQOSHV_VIRTIOSHMEM:
		rc = cdev_ioctl_mmio_shmem(cfile, argp);
		break;
	case COQOSHV_MMIOFD:
		rc = cdev_ioctl_mmio_fd(cfile, argp);
		break;
	case COQOSHV_CV_KICKFD:
		rc = coqoshv_channel_cv_rx_bind(cfile->mmio, argp);
		break;
	case COQOSHV_CV_CALLFD:
		rc = coqoshv_channel_cv_tx_bind(guest, cfile->mmio, argp);
		break;
	case COQOSHV_IOMMU_CONFIG:
		rc = 0; /* backward compatibility */
		break;
	case COQOSHV_ID:
		rc = cdev_ioctl_module_id(cfile, argp);
		break;
	case COQOSHV_STM_UPDATE_CONFIG:
		rc = coqoshv_update_stm_config(argp);
		break;
	default:
		rc = -EINVAL;
		break;
	}

	return rc;
}

/*
 * MMAP to userspace (DEPRECATED)
 * ==============================
 *
 * Userspace application can map guest memory regions to its memory space.
 * Since there can be many memory regions available for mapping, desired
 * region is designated by mmap offset paramater.
 *
 * Offset parameter in user space is represented as a bitmap:
 *
 *         +------------+------------+------------+-----------+
 * Values: |   unused   |  region ID |   MMIO ID  |   zeroes  |
 *         +------------+------------+------------+-----------+
 *   Bits:    63 .. 28     27 .. 20     19 .. 12     11 .. 0
 *
 * There're two possible cases:
 *
 * 1. If MMIO ID (=N) is not zero, it represents MMIO instance with ID value
 *    of (N - 1).
 *
 * 2. If memory region ID (=N) is not zero, it represents guest memory region
 *    with ID (index) value of (N - 1).
 *
 * MMIO ID and memory region ID can't be zero or non-zero at the same time.
 * Since both ID fields have 8-bits length, an application can map up to 255
 * MMIO device regions and up to 255 guest system memory regions at the same
 * time.
 *
 * Memory region is not fully mapped to user memory space after mmap returned.
 * Page fault handler will map only required pages on first acccess to them.
 */
static int cdev_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct cdev_file *cfile = file->private_data;
	struct coqoshv_guest_dev *guest = cfile->guest;
	u8 mmio_id = vma->vm_pgoff & 0xff;
	u8 region_id = (vma->vm_pgoff >> 8) & 0xff;

	if ((!mmio_id && !region_id) || (mmio_id && region_id))
		return -EINVAL;

	vma->vm_pgoff = 0; /* reset mmap offset */

	if (mmio_id) {
		struct coqoshv_mmio_dev *mmio = cfile->mmio;

		vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);

		return vm_iomap_memory(vma, mmio->mem.address, mmio->mem.size);
	} else if (region_id <= guest->nregions) {
		struct coqos_mem_region *region =
			&guest->regions[region_id - 1];

		return coqos_mem_file_region_mmap(cfile->ep, region, vma);
	}

	return -EINVAL;
}

static int cdev_open(struct inode *inodep, struct file *file)
{
	struct coqoshv_guest_dev *guest = coqos_cdev_private_data(inodep);
	struct cdev_file *cfile;

	cfile = kzalloc(sizeof(*cfile), GFP_KERNEL);
	if (!cfile)
		return -ENOMEM;

	cfile->ep = coqos_iommu_ep_create(guest->iommu, &guest->pdev->dev);
	if (IS_ERR(cfile->ep)) {
		int rc = PTR_ERR(cfile->ep);

		kfree(cfile);
		return rc;
	}

	cfile->guest = guest;

	file->private_data = cfile;

	return 0;
}

static int cdev_release(struct inode *inode, struct file *file)
{
	struct cdev_file *cfile = file->private_data;
	struct coqoshv_guest_dev *guest = cfile->guest;

	if (cfile->mmio) {
		/*
		 * It's necessary to synchronize access to the mmio->filep
		 * fields.
		 */
		mutex_lock(&guest->mmio_lock);
		cfile->mmio->filep = NULL;
		mutex_unlock(&guest->mmio_lock);
	}

	if (cfile->ep)
		coqos_iommu_ep_put(cfile->ep);

	kfree(cfile);

	return 0;
}

const struct file_operations coqoshv_cdev_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = cdev_ioctl,
	.mmap = cdev_mmap,
	.open = cdev_open,
	.release = cdev_release,
};
