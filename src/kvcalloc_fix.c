// SPDX-License-Identifier: GPL-2.0-only
/*
 * kvcalloc_fix.c - Out-of-tree kprobe hijack replacing kcalloc/kfree with
 * kvcalloc/kvfree in gh_vm_mem_alloc() / gh_vm_mem_reclaim() so guests > 2 GB
 * do not fail with high-order kmalloc ENOMEM on android14-6.1 GKI.
 *
 * Refcount safety: takes a module reference for every allocated mapping and
 * releases it on reclaim, preventing module unload while vmalloc-backed
 * mappings are still live.
 */

#define pr_fmt(fmt) "gunyah_qcom_fix: " fmt

#include <linux/kprobes.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/overflow.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>

#include "vm_mgr_internal.h"

typedef int (*account_locked_vm_fn)(struct mm_struct *mm, unsigned long pages, bool inc);
typedef int (*gh_rm_mem_reclaim_fn)(struct gh_rm *rm, struct gh_rm_mem_parcel *parcel);
typedef int (*gh_rm_get_vmid_fn)(struct gh_rm *rm, u16 *vmid);

static account_locked_vm_fn p_account_locked_vm;
static gh_rm_mem_reclaim_fn p_gh_rm_mem_reclaim;
static gh_rm_get_vmid_fn p_gh_rm_get_vmid;

static bool kp_alloc_registered;
static bool kp_reclaim_registered;
static atomic_t kv_live_refs = ATOMIC_INIT(0);

static inline bool kv_pages_are_mergeable(struct page *a, struct page *b)
{
	return page_to_pfn(a) + 1 == page_to_pfn(b);
}

static inline bool kv_mem_overlap(struct gh_vm_mem *a, u64 addr, u64 size)
{
	u64 a_end = a->guest_phys_addr + (a->npages << PAGE_SHIFT);
	u64 end = addr + size;

	return a->guest_phys_addr < end && addr < a_end;
}

static struct gh_vm_mem *kv_mem_find_by_label(struct gh_vm *ghvm, u32 label)
{
	struct gh_vm_mem *mapping;

	list_for_each_entry(mapping, &ghvm->memory_mappings, list)
		if (mapping->parcel.label == label)
			return mapping;

	return NULL;
}

static void kv_mem_reclaim_mapping(struct gh_vm *ghvm, struct gh_vm_mem *mapping)
{
	int ret = 0;

	if (mapping->parcel.mem_handle != GH_MEM_HANDLE_INVAL) {
		ret = p_gh_rm_mem_reclaim(ghvm->rm, &mapping->parcel);
		if (ret)
			pr_warn("kvcalloc: failed to reclaim parcel label %u: %d\n",
				mapping->parcel.label, ret);
	}

	if (!ret) {
		unpin_user_pages(mapping->pages, mapping->npages);
		p_account_locked_vm(ghvm->mm, mapping->npages, false);
	}

	kvfree(mapping->pages);
	kfree(mapping->parcel.acl_entries);
	kvfree(mapping->parcel.mem_entries);

	list_del(&mapping->list);
}

/* Non-static so clang emits a clean BTI landing pad at function entry */
noinline void gh_vm_mem_reclaim_kv(struct gh_vm *ghvm)
{
	struct gh_vm_mem *mapping, *tmp;

	mutex_lock(&ghvm->mm_lock);

	list_for_each_entry_safe(mapping, tmp, &ghvm->memory_mappings, list) {
		kv_mem_reclaim_mapping(ghvm, mapping);
		kfree(mapping);
		if (atomic_dec_if_positive(&kv_live_refs) >= 0)
			module_put(THIS_MODULE);
	}

	mutex_unlock(&ghvm->mm_lock);
}

noinline int gh_vm_mem_alloc_kv(struct gh_vm *ghvm,
				struct gh_userspace_memory_region *region,
				bool lend)
{
	struct gh_vm_mem *mapping, *tmp_mapping;
	struct page *curr_page, *prev_page;
	struct gh_rm_mem_parcel *parcel;
	unsigned long i, j;
	long pinned;
	int ret = 0;
	unsigned int gup_flags;
	size_t entry_size;
	u16 vmid;

	if (!region->memory_size || !PAGE_ALIGNED(region->memory_size) ||
	    !PAGE_ALIGNED(region->userspace_addr) ||
	    !PAGE_ALIGNED(region->guest_phys_addr))
		return -EINVAL;

	if (overflows_type(region->guest_phys_addr + region->memory_size, u64))
		return -EOVERFLOW;

	if (!try_module_get(THIS_MODULE))
		return -ENODEV;

	ret = mutex_lock_interruptible(&ghvm->mm_lock);
	if (ret) {
		module_put(THIS_MODULE);
		return ret;
	}

	mapping = kv_mem_find_by_label(ghvm, region->label);
	if (mapping) {
		ret = -EEXIST;
		goto unlock;
	}

	list_for_each_entry(tmp_mapping, &ghvm->memory_mappings, list) {
		if (kv_mem_overlap(tmp_mapping, region->guest_phys_addr,
				   region->memory_size)) {
			ret = -EEXIST;
			goto unlock;
		}
	}

	mapping = kzalloc(sizeof(*mapping), GFP_KERNEL_ACCOUNT);
	if (!mapping) {
		ret = -ENOMEM;
		goto unlock;
	}

	mapping->guest_phys_addr = region->guest_phys_addr;
	mapping->npages = region->memory_size >> PAGE_SHIFT;
	parcel = &mapping->parcel;
	parcel->label = region->label;
	parcel->mem_handle = GH_MEM_HANDLE_INVAL;
	parcel->mem_type = GH_RM_MEM_TYPE_NORMAL;

	ret = p_account_locked_vm(ghvm->mm, mapping->npages, true);
	if (ret)
		goto free_mapping;

	mapping->pages = kvcalloc(mapping->npages, sizeof(*mapping->pages),
				  GFP_KERNEL_ACCOUNT);
	if (!mapping->pages) {
		ret = -ENOMEM;
		mapping->npages = 0;
		goto unlock_pages;
	}

	gup_flags = FOLL_LONGTERM;
	if (region->flags & GH_MEM_ALLOW_WRITE)
		gup_flags |= FOLL_WRITE;

	pinned = pin_user_pages_fast(region->userspace_addr, mapping->npages,
				     gup_flags, mapping->pages);
	if (pinned < 0) {
		ret = (int)pinned;
		goto free_pages;
	} else if ((unsigned long)pinned != mapping->npages) {
		ret = -EFAULT;
		mapping->npages = (unsigned long)pinned;
		goto unpin_pages;
	}

	if (lend) {
		parcel->n_acl_entries = 1;
		mapping->share_type = VM_MEM_LEND;
	} else {
		parcel->n_acl_entries = 2;
		mapping->share_type = VM_MEM_SHARE;
	}

	parcel->acl_entries = kcalloc(parcel->n_acl_entries,
				      sizeof(*parcel->acl_entries), GFP_KERNEL);
	if (!parcel->acl_entries) {
		ret = -ENOMEM;
		goto unpin_pages;
	}

	if (region->flags & GH_MEM_ALLOW_READ)
		parcel->acl_entries[0].perms |= GH_RM_ACL_R;
	if (region->flags & GH_MEM_ALLOW_WRITE)
		parcel->acl_entries[0].perms |= GH_RM_ACL_W;
	if (region->flags & GH_MEM_ALLOW_EXEC)
		parcel->acl_entries[0].perms |= GH_RM_ACL_X;

	if (!lend) {
		ret = p_gh_rm_get_vmid(ghvm->rm, &vmid);
		if (ret)
			goto free_acl;

		parcel->acl_entries[1].vmid = cpu_to_le16(vmid);
		parcel->acl_entries[1].perms = GH_RM_ACL_R | GH_RM_ACL_W | GH_RM_ACL_X;
	}

	parcel->n_mem_entries = 1;
	for (i = 1; i < mapping->npages; i++) {
		if (!kv_pages_are_mergeable(mapping->pages[i - 1], mapping->pages[i]))
			parcel->n_mem_entries++;
	}

	parcel->mem_entries = kvcalloc(parcel->n_mem_entries,
				       sizeof(parcel->mem_entries[0]),
				       GFP_KERNEL_ACCOUNT);
	if (!parcel->mem_entries) {
		ret = -ENOMEM;
		goto free_acl;
	}

	prev_page = mapping->pages[0];
	parcel->mem_entries[0].phys_addr = cpu_to_le64(page_to_phys(prev_page));
	entry_size = PAGE_SIZE;
	for (i = 1, j = 0; i < mapping->npages; i++) {
		curr_page = mapping->pages[i];
		if (kv_pages_are_mergeable(prev_page, curr_page)) {
			entry_size += PAGE_SIZE;
		} else {
			parcel->mem_entries[j].size = cpu_to_le64(entry_size);
			j++;
			parcel->mem_entries[j].phys_addr =
				cpu_to_le64(page_to_phys(curr_page));
			entry_size = PAGE_SIZE;
		}
		prev_page = curr_page;
	}
	parcel->mem_entries[j].size = cpu_to_le64(entry_size);

	list_add(&mapping->list, &ghvm->memory_mappings);
	atomic_inc(&kv_live_refs);
	mutex_unlock(&ghvm->mm_lock);
	/* Keep module ref held until kv_mem_reclaim_mapping releases it */
	return 0;

free_acl:
	kfree(parcel->acl_entries);
unpin_pages:
	unpin_user_pages(mapping->pages, (unsigned long)pinned);
free_pages:
	kvfree(mapping->pages);
unlock_pages:
	p_account_locked_vm(ghvm->mm, mapping->npages, false);
free_mapping:
	kfree(mapping);
unlock:
	mutex_unlock(&ghvm->mm_lock);
	module_put(THIS_MODULE);
	return ret;
}

static int kp_alloc_pre(struct kprobe *p, struct pt_regs *regs)
{
	instruction_pointer_set(regs, (unsigned long)gh_vm_mem_alloc_kv);
	return 1;
}

static int kp_reclaim_pre(struct kprobe *p, struct pt_regs *regs)
{
	instruction_pointer_set(regs, (unsigned long)gh_vm_mem_reclaim_kv);
	return 1;
}

static struct kprobe kp_alloc = {
	.symbol_name = "gh_vm_mem_alloc",
	.pre_handler = kp_alloc_pre,
};

static struct kprobe kp_reclaim = {
	.symbol_name = "gh_vm_mem_reclaim",
	.pre_handler = kp_reclaim_pre,
};

int gh_kvcalloc_init(unsigned long (*lookup)(const char *name))
{
	int ret;

	p_account_locked_vm = (account_locked_vm_fn)lookup("account_locked_vm");
	p_gh_rm_mem_reclaim = (gh_rm_mem_reclaim_fn)lookup("gh_rm_mem_reclaim");
	p_gh_rm_get_vmid = (gh_rm_get_vmid_fn)lookup("gh_rm_get_vmid");

	if (!p_account_locked_vm || !p_gh_rm_mem_reclaim || !p_gh_rm_get_vmid) {
		pr_err("kvcalloc: symbol lookup failed (acct=%px reclaim=%px vmid=%px)\n",
		       p_account_locked_vm, p_gh_rm_mem_reclaim, p_gh_rm_get_vmid);
		return -ENOENT;
	}

	ret = register_kprobe(&kp_reclaim);
	if (ret) {
		pr_err("kvcalloc: register_kprobe(gh_vm_mem_reclaim) failed: %d\n", ret);
		return ret;
	}
	kp_reclaim_registered = true;

	ret = register_kprobe(&kp_alloc);
	if (ret) {
		pr_err("kvcalloc: register_kprobe(gh_vm_mem_alloc) failed: %d\n", ret);
		unregister_kprobe(&kp_reclaim);
		kp_reclaim_registered = false;
		return ret;
	}
	kp_alloc_registered = true;

	pr_info("kvcalloc: kprobe hijack active (gh_vm_mem_alloc=%px gh_vm_mem_reclaim=%px)\n",
		kp_alloc.addr, kp_reclaim.addr);
	return 0;
}

void gh_kvcalloc_exit(void)
{
	if (kp_alloc_registered) {
		unregister_kprobe(&kp_alloc);
		kp_alloc_registered = false;
	}
	if (kp_reclaim_registered) {
		unregister_kprobe(&kp_reclaim);
		kp_reclaim_registered = false;
	}
}
