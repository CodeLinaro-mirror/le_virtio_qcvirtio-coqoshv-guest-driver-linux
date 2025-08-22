#
# Kbuild for Coqoshv
#

ccflags-y := -I$(src)/include/

# --tags to take into account non-annotated tags
# --dirty to mark version with uncommitted changes as dirty
# check various variables as settings are use-case dependent
GIT_MODDIR = $(shell git -C "$(MODDIR)" describe --tags --abbrev --dirty| sed 's/^v//')
GIT_VERSION = $(shell \
    if [ -n "$(GIT_MODDIR)" ]; then \
        echo "$(GIT_MODDIR)"; \
    else \
        git -C "$(M)" describe --tags --abbrev --dirty| sed 's/^v//'; \
    fi)
ccflags-y += -DDRIVER_VERSION=\"$(GIT_VERSION)\"

# During development, to turn-off treating warning as error, pass
# `CFLAGS_MODULE=-Wno-error` to make as an argument or environment variable.
ccflags-y += -Werror

coqoshv-y := \
	common/coqos-cdev.o \
	common/coqos-efd.o \
	common/coqos-mem-anon.o \
	common/coqos-mem-dmabuf.o \
	common/coqos-mem-file.o \
	common/coqos-mem-file-ops.o \
	common/coqos-mem-ioctl.o \
	common/coqos-mem-iommu.o \
	common/coqos-mem-ops.o \
	common/coqos-module.o \
	common/linux/lib/interval_tree.o \
	common/linux/lib/rbtree.o \
	cdev-ops.o \
	channel.o \
	driver.o \
	dt-parse.o \
	sysfs.o

obj-m += coqoshv.o
