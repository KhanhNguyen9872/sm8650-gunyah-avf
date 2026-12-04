/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal subset of android14-6.1 drivers/virt/gunyah/vm_mgr.h
 * Exact KMI-frozen struct layout for gh_vm and gh_vm_mem.
 */
#ifndef _SM8650_GH_VM_MGR_INTERNAL_H
#define _SM8650_GH_VM_MGR_INTERNAL_H

#include <linux/gunyah_rsc_mgr.h>
#include <linux/gunyah_vm_mgr.h>
#include <linux/kref.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/rbtree.h>
#include <linux/rwsem.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <uapi/linux/gunyah.h>

enum gh_vm_mem_share_type {
	VM_MEM_SHARE,
	VM_MEM_LEND,
};

struct gh_vm_mem {
	struct list_head list;
	enum gh_vm_mem_share_type share_type;
	struct gh_rm_mem_parcel parcel;

	__u64 guest_phys_addr;
	struct page **pages;
	unsigned long npages;
};

struct gh_vm {
	u16 vmid;
	struct gh_rm *rm;
	struct device *parent;
	enum gh_rm_vm_auth_mechanism auth;
	struct gh_vm_dtb_config dtb_config;
	struct gh_vm_firmware_config fw_config;

	struct notifier_block nb;
	enum gh_rm_vm_status vm_status;
	wait_queue_head_t vm_status_wait;
	struct rw_semaphore status_lock;
	struct gh_vm_exit_info exit_info;

	struct work_struct free_work;
	struct kref kref;
	struct mm_struct *mm;
	struct mutex mm_lock;
	struct list_head memory_mappings;
	struct mutex fn_lock;
	struct list_head functions;
	struct mutex resources_lock;
	struct list_head resources;
	struct list_head resource_tickets;
	struct rb_root mmio_handler_root;
	struct rw_semaphore mmio_handler_lock;
};

int gh_kvcalloc_init(unsigned long (*lookup)(const char *name));
void gh_kvcalloc_exit(void);
void gh_vm_mem_reclaim_kv(struct gh_vm *ghvm);
int gh_vm_mem_alloc_kv(struct gh_vm *ghvm,
		       struct gh_userspace_memory_region *region,
		       bool lend);

#endif
