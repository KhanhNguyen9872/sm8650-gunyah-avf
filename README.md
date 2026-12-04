# sm8650-gunyah-avf

Out-of-tree GKI kernel module (`gunyah_qcom_fix.ko`) and KernelSU / ReSukiSU / Magisk module to enable the Android Virtualization Framework (AVF) and fix Gunyah VM startup on Qualcomm Snapdragon 8 Gen 3 (`SM8650`) devices running `android14-6.1` GKI kernels without recompiling `boot.img`.

## Problem Summary

On `SM8650` devices running `android14-6.1`, the Gunyah hypervisor (`hyp.mbn`) runs at EL2 and `/dev/gunyah` is present, but AVF and user-space VMMs (`crosvm`, `virtmgr`) typically fail for three reasons:

1. **SCM VMID mismatch in stock `gunyah_qcom.ko`**: Stock `drivers/virt/gunyah/gunyah_qcom.c` hardcodes `QCOM_SCM_VMID_HLOS` as the source VMID during memory share/reclaim instead of querying the caller's actual VMID via `gh_rm_get_vmid()` and mapping VMIDs above `QCOM_SCM_MAX_MANAGED_VMID (0x3F)` to `QCOM_SCM_RM_MANAGED_VMID (0x3A)`. On `SM8650`, this causes Gunyah Resource Manager to reject `GH_RM_RPC_VM_START (0x56000004)` with `Error: 2` (`misc gunyah: Failed to start VM: -19`).
2. **High-order `kmalloc` OOM for guests > 2 GB**: Stock `drivers/virt/gunyah/vm_mgr_mm.c` uses `kcalloc()` instead of `kvcalloc()` for `mapping->pages` and `parcel->mem_entries`. Allocating a 4 GB guest requests an 8 MB contiguous slab (`order > MAX_ORDER`), causing `gh_vm_mem_alloc()` to fail with `ENOMEM (os error 12)`.
3. **Disabled hypervisor boot properties**: OEM bootloaders often pass `androidboot.hypervisor.protected_vm.supported = "false"` and leave `ro.boot.hypervisor.vm.supported` and `ro.boot.hypervisor.version` unset, causing `virtmgr` to abort before invoking `crosvm`.
4. **SELinux policy denials in Enforcing mode**: `virtualizationservice` requires `mlstrustedsubject` and `setrlimit` permissions to raise `RLIMIT_MEMLOCK` across MLS categories, and `vendor_gunyah_dev` (`/dev/gunyah`) requires `mlstrustedobject` and `chr_file` access for `crosvm` and client domains.

## Architecture

| Component | Path | Purpose |
| :--- | :--- | :--- |
| Kernel module (SCM VMID) | `src/qcom_fix_main.c` | Out-of-tree replacement for `gunyah_qcom.ko` implementing `gh_rm_get_vmid()` and `qcom_scm_map_vmid()`. Resolves `qcom_scm_assign_mem` and Gunyah RM symbols dynamically via `kprobe("kallsyms_lookup_name")` to avoid vendor `MODVERSIONS` CRC mismatches. |
| Large-RAM fix (`>2 GB`) | `src/kvcalloc_fix.c` | Optional (`fix_large_mem=1`) kprobe hijack on `gh_vm_mem_alloc` / `gh_vm_mem_reclaim` replacing `kcalloc`/`kfree` with `kvcalloc`/`kvfree`, with module refcounting to prevent unload while vmalloc-backed mappings are live. |
| Early boot script | `module/post-fs-data.sh` | Sets `ro.boot.hypervisor.version=gunyah`, `ro.boot.hypervisor.protected_vm.supported=true`, and `ro.boot.hypervisor.vm.supported` (`false` by default for Protected-only `SM8650`, toggleable in WebUI) before `virtualizationservice` starts. |
| SELinux policy | `module/sepolicy.rule` | Grants `mlstrustedsubject`, `mlstrustedobject`, `process:setrlimit`, and `vendor_gunyah_dev` permissions for AVF and `crosvm`. |
| Late-start loader | `module/service.sh` | Configures `transparent_hugepage/shmem_enabled=advise` for 2-5 GB `--hugepages` VMs, unloads stock `gunyah_qcom`, and loads `gunyah_qcom_fix.ko` when auto-load is enabled, with an `insmod` marker bootloop guard. |
| WebUI | `module/webroot/index.html` | Offline KernelSU / ReSukiSU WebUI with hold-to-load/unload, auto-load, `kvcalloc`, `shmem THP`, unprotected prop, and `debug_log` toggles, live 2MB/4MB contiguous RAM status, Drop Caches, `vm info`, and module/`dmesg` logs. |
| Quick action | `module/action.sh` | Module card Action entry point that applies hypervisor properties, loads `gunyah_qcom_fix.ko`, and prints status + `vm info`. |
| Verification script | `module/test_avf.sh` | Verifies module state, hypervisor properties, `vm info`, Microdroid boot, and kernel logs in under one minute. |

## Supported Targets

| Target KMI | DDK Container | Notes |
| :--- | :--- | :--- |
| `android14-6.1` | `ghcr.io/ylarod/ddk-min:android14-6.1-20260313` | Verified against `6.1.145-android14-9` (`SM8650`, `CONFIG_GUNYAH=y`, `CONFIG_GUNYAH_PLATFORM_HOOKS=y`, `gunyah_qcom` as LKM). |

> Verified on REDMAGIC 9 Pro+ (`NX768J`, `SM8650`, `6.1.145-android14-9`, SELinux `Enforcing`): protected VMs boot `pvmfw` and Linux guest kernels (`crosvm --hypervisor gunyah --protected-vm --pci mem=[start=0x2c000000,size=0x2000000],cam=[start=0x2e000000,size=0x1000000]`). Note that commercial `SM8650` `hyp.mbn` firmware rejects unprotected VMs (`GH_RM_VM_AUTH_NONE`) at EL2.

## Installation

1. Download `avf-gunyah-sm8650-<version>-android14-6.1.zip` from the [Releases](../../releases) page.
2. Flash the ZIP in KernelSU, ReSukiSU, or Magisk Manager.
3. Reboot the device.
4. Open the module **WebUI** in KernelSU / ReSukiSU Manager, press and hold **Hold to Load** to verify `gunyah_qcom_fix.ko` loads cleanly on your kernel, then enable **Auto-load on boot** (disabled by default on fresh installs as a safety precaution).

## Verification

Run the bundled verification script as root after rebooting:

```sh
su -c "sh /data/adb/modules/avf_gunyah_sm8650/test_avf.sh"
```

To test the kernel module manually without rebooting:

```sh
su -c "rmmod gunyah_qcom; insmod /data/local/tmp/gunyah_qcom_fix.ko debug_log=1 && dmesg | grep gunyah_qcom_fix"
```

Runtime logs and bootloop guard state are stored in `/data/adb/avf_gunyah_sm8650/`. If the loader is blocked after a crash, reset the guard with:

```sh
su -c "sh /data/adb/modules/avf_gunyah_sm8650/service.sh reset"
```

## Building from Source

### GitHub Actions

Push a tag matching `v*` (for example `v1.0.0`) or trigger the **Build and Release** workflow manually from the Actions tab. The workflow builds `gunyah_qcom_fix.ko` inside `ghcr.io/ylarod/ddk-min:android14-6.1-20260313`, enforces a zero-warning gate, packages the flashable ZIP, generates `SHA256SUMS.txt`, and publishes a GitHub Release on tag pushes.

### Local Docker Build

```sh
docker run --rm -v "$PWD:/work" -w /work \
  ghcr.io/ylarod/ddk-min:android14-6.1-20260313 \
  make VER=android14-6.1

mkdir -p module/bin/android14-6.1
cp out/android14-6.1/gunyah_qcom_fix.ko module/bin/android14-6.1/
(cd module && zip -r9 ../avf-gunyah-sm8650-android14-6.1.zip .)
```

## Hardware Limits Measured on SM8650 (REDMAGIC 9 Pro+ / NX768J)

Verified on `6.1.145-android14-9`, 24 GB host RAM, SELinux `Enforcing`, with `shmem_enabled=advise` and `crosvm --hugepages`:

| Guest RAM | vCPUs | Result | Notes |
| :--- | :--- | :--- | :--- |
| `4096 MB` | `6` | Boot OK (`0.245s` to `/init`) | Recommended balanced configuration |
| `5120 MB` | `4` | Boot OK (`0.237s` to `/init`) | Maximum verified RAM on stock 14 MB `gunyah_hyp_region` |
| `5120 MB` | `8` | `RM Error: 2 (-19)` | Exceeds 14 MB EL2 `gunyah_hyp_region@80000000` heap |
| `5376 MB+` | `4` | `RM Error: 2 (-19)` | Fixed by Qualcomm signed `hyp.mbn` + adjacent `cpusys_vm_region@80e00000` |

## Notes for Snapdragon 8 Gen 3 (SM8650)

- Pass `--hugepages` and `--pci mem=[start=0x2c000000,size=0x2000000],cam=[start=0x2e000000,size=0x1000000]` when invoking stock AOSP `crosvm` in `--protected-vm` mode.
- Commercial `SM8650` `hyp.mbn` rejects unprotected VMs (`GH_RM_VM_AUTH_NONE`) at EL2; use Protected VM (`--protected-vm` with `pvmfw`).
- Stock `pvmfw` embeds the public AOSP `testkey_rsa4096.pem` key, allowing custom Linux kernels and `edk2-gunyah.fd` (UEFI) images signed with `avbtool` to pass verification without reflashing `pvmfw`.
- When using third-party VMM apps such as DroidVM on `SM8650`, disable **Prepare Lend mTHP** (manual 2 MB THP collapse split-lend triggers an EL2 fault on `SM8650`).

## Credits

- SM8650 Gunyah SCM VMID patch logic: [Andy312432](https://github.com/Andy312432/android_kernel_samsung_sm8650_gunyah), [Yizhou147](https://github.com/Yizhou147/Xiaomi14-8Gen3-Gunyah-Fix)
- GKI DDK container and out-of-tree LKM packaging patterns: [ylarod/ddk](https://github.com/ylarod/ddk), [Dere3046/_patchHarmony](https://github.com/Dere3046/_patchHarmony)

## License

GPL-2.0-only. See [LICENSE](LICENSE).
