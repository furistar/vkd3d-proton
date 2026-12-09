# Phase 1 report — vkd3d-proton fd-sharing bridge

Workspace: `/tmp/opencode/vkd3d-fd` (writable copy of upstream master `71cae09`, vkd3d-proton 3.2.0).
Nothing in `/home/madeleine/dev/triforce`, any worktree, the game folder, or the installed Proton
prefixes was modified. Only private copies of Proton DLLs were made into `/tmp/opencode/vkd3d-fd/wineprefix-test`.

## 1. Toolchain findings and exact build steps

Available: `winegcc`, `x86_64-w64-mingw32-{gcc,g++,ar,windres}`, `ninja 1.13.2`,
`glslangValidator 11:16.6.0`, `gcc`, `python3`, `git`, RADV `26.3.1` (Vulkan 1.4.363,
`VK_KHR_external_memory_fd`/`external_semaphore_fd` present natively).

Missing: system `meson`; `x86_64-w64-mingw32-widl` binary (meson's cross-file fallback
`widl-mingw-tools-fallback` resolved it anyway). Submodules were uninitialised.

Exact steps used:

```bash
cd /tmp/opencode/vkd3d-fd
python3 -m venv /tmp/opencode/vkd3d-fd-venv
/tmp/opencode/vkd3d-fd-venv/bin/pip install meson      # meson 1.12.1
git submodule update --init --recursive                # Vulkan-Headers v1.4.362, SPIRV-Headers, dxil-spirv + deps
export PATH=/tmp/opencode/vkd3d-fd-venv/bin:$PATH
meson setup build-win64 --cross-file build-win64.txt -Denable_tests=false --buildtype=release
ninja -C build-win64
```

Baseline build succeeded (`/tmp/opencode/vkd3d-fd-build-baseline.log`). Patched build
also succeeded (`/tmp/opencode/vkd3d-fd-build-patched.log`).

Artifacts (Wine DLL pair, both built from the patched tree):
- `/tmp/opencode/vkd3d-fd/build-win64/libs/d3d12/d3d12.dll` (624 KB)
- `/tmp/opencode/vkd3d-fd/build-win64/libs/d3d12core/d3d12core.dll` (20.6 MB)
- private prefix copies: `/tmp/opencode/vkd3d-fd/wineprefix-test/drive_c/windows/system32/{d3d12,d3d12core,dxgi}.dll`
  (`dxgi.dll` is a private copy from GE-Proton, required as an import of d3d12core.dll).

To load the pair in a private prefix (what worked):
```
WINEDLLOVERRIDES='dxgi=n,d3d12=n,d3d12core=n,mscoree,mshtml='
VKD3D_FD_SHARING=1 VKD3D_DEBUG=all
```
Registry overrides for `d3d12`/`d3d12core` = native were also set in the private prefix.

## 2. The decisive finding: the Wine Vulkan layer, not vkd3d, is the gate

Probe source/binary: `/tmp/opencode/vkd3d-fd/probe/wine_vkfd_probe.c` / `.exe`.
It loads `vulkan-1.dll`, enumerates extensions and tries device creation + proc lookup.

Logs: `probe/wine_vkfd_probe.log` (system Wine 11.22), `probe/wine_vkfd_probe_ge.log`
(GE-Proton11-14), `probe/wine_vkfd_probe_cachy.log` (Proton-CachyOS 11.0).

| Stack | `VK_KHR_external_memory_fd` | `VK_KHR_external_semaphore_fd` | device create with fd ext |
|---|---|---|---|
| native RADV 26.3.1 | present (rev 1) | present (rev 1) | n/a |
| system Wine 11.22 | **missing** | **missing** | `vr=-7` (VK_ERROR_EXTENSION_NOT_PRESENT) |
| Proton-CachyOS 11.0 | **missing** | **missing** | `vr=-7` |
| GE-Proton11-14 | **present (rev 1)** | **missing** | memory-only `vr=0`; both `vr=-7` |

GE-Proton memory-fd-only device proc addresses:
```
vkGetMemoryFdKHR      = 0x00006fffff018f10   (non-null)
vkGetSemaphoreFdKHR   = null
vkImportMemoryFdKHR   = null   (this command does not exist in Vulkan at all)
vkImportSemaphoreFdKHR = null
```

Two corrections to the scope's premises:
1. **There is no `vkImportMemoryFdKHR` Vulkan command.** Memory fd import is the
   `VkImportMemoryFdInfoKHR` struct in `vkAllocateMemory`'s pNext chain. The patch uses that,
   and import works under GE-Proton (see the test log below) despite the null proc lookup.
2. Removing the `#ifdef _WIN32` guard is indeed useless (non-Windows branch is E_NOTIMPL), but
   even on `_WIN32` the limiting factor is `winevulkan`'s extension whitelist, which is
   identical to the problem on CachyOS Proton.

No semaphore fd support exists on any Wine stack tested → **no Vulkan-level cross-process
fence/queue-family handoff**. Fence `CreateSharedHandle` correctly falls back to the Win32/KMT path.

## 3. Patched source diff summary

Patch file: `/tmp/opencode/vkd3d-fd/fd-bridge.patch` (409 lines; 295 insertions, 9 deletions).
`git diff --stat`:
```
 libs/vkd3d/device.c        | 243 +++++++++++++++++++++++++++++++++++++++++++++++++
 libs/vkd3d/resource.c      |  34 +++++--
 libs/vkd3d/vkd3d_private.h |  12 +++
 libs/vkd3d/vulkan_procs.h  |  15 +++
```

- `vkd3d_private.h`: `KHR_external_memory_fd` / `KHR_external_semaphore_fd` fields in
  `vkd3d_vulkan_info`; `VKD3D_FD_HANDLE_TAG 0xf0000000` convention; declarations of
  `vkd3d_fd_sharing_enabled()`, `vkd3d_fd_make_handle()`, `vkd3d_fd_from_handle()`.
- `vulkan_procs.h`: device proc `vkGetMemoryFdKHR`, `vkGetSemaphoreFdKHR`,
  `vkImportSemaphoreFdKHR` (with a comment that memory import is pNext).
- `device.c`: both fd extensions added to `optional_device_extensions` (enabled only if the
  Wine device advertises them); `CreateSharedHandle` exports textures via
  `vkGetMemoryFdKHR(OPAQUE_FD)` and fences via `vkGetSemaphoreFdKHR`, returning a tagged
  HANDLE; `OpenSharedHandle` imports textures via the SHM metadata record
  (`XEMFG_FD_META_SHM`) + `VkImportMemoryFdInfoKHR` and fences via `vkImportSemaphoreFdKHR`.
  A read-only `/tmp/vkd3d-fd/<name>.meta` sidecar remains only as a legacy fallback for
  callers that do not map the SHM yet; the exporter no longer writes it. All new behaviour
  is gated on `VKD3D_FD_SHARING=1` (and import name via `VKD3D_FD_IMPORT_NAME`) and fails
  closed instead of falling back to Win32/KMT; the Win32 path is used only when fd sharing
  is off.
- `resource.c`: `d3d12_resource_create_committed()` adds `VkImportMemoryFdInfoKHR` pNext for
  tagged handles and sets `OPAQUE_FD` (instead of `OPAQUE_WIN32`) on the export path.

This is a *minimal research bridge*, not a production API: the HANDLE tag carries only the
fd integer and the metadata name is fixed; real use needs a namespaced, authenticated channel.

## 4. Synthetic test and exact logs

Sources: `test/native_vkfd_bridge.c`, `test/wine_fd_share_test.c`; binaries built in `test/`.
Full combined log: `test/combined10.log` (and 8/9/11/12/13/14 for pid/handoff diagnosis).

What the log proves (GE-Proton Wine, patched DLL pair, `VKD3D_FD_SHARING=1`):

```
[wine] D3D12CreateDevice hr=0x00000000
[wine] CreateCommittedResource(shared) hr=0x00000000
info:vkd3d-proton:vkd3d_fd_get_metadata: VKD3D_FD_META shm generation=1 dev=… ino=…
info:vkd3d-proton:d3d12_device_CreateSharedHandle: Exported shared texture as OPAQUE_FD fd 65 (handle 00000000f0000041).
[wine] CreateSharedHandle hr=0x00000000 handle=00000000F0000041 (tag=FD)
[wine] published handoff: pid=746049 (host) fd=65
info:vkd3d-proton:d3d12_resource_create_committed: Importing shared texture from OPAQUE_FD fd 65.
[wine] OpenSharedHandle(fd) hr=0x00000000 imported=000000000084EF20
[wine] CreateSharedHandle(fence) hr=0x00000000 handle=00000000000000A8 (tag=WIN32)   <-- pre-fail-closed build
[native] vkGetMemoryFdKHR(image) vr=0 fd=18
[native] vkGetSemaphoreFdKHR vr=0 fd=20
[native] wine handoff: launcher_pid=746049 fd=65
[native] discovered app host pid=746108
[native] pidfd_open -> 21 (errno 2)
[native] pidfd_getfd -> -1 (errno 1)   <-- EPERM/EBADF: fd 65 is not a host fd in the Wine app
```

(The fence line above predates the fail-closed change: with `VKD3D_FD_SHARING=1` a fence export
now fails with `E_FAIL` when the Wine Vulkan exposes no `VK_KHR_external_semaphore_fd`, instead of
returning a Win32 handle the XeFG host cannot consume.)

Native stage 1 (RADV) export works; Wine-side D3D12 fd export **and import** work at the Vulkan
level. The final handoff fails: `pidfd_getfd` cannot duplicate the number returned by
`vkGetMemoryFdKHR` out of the Wine process (`/proc/<app>/fd/<n>` is a pipe or absent; the real
`/dmabuf:` fd lives in the Wine services/wineserver process set). Wine's integer fd is a
Wine-managed fd, not a directly usable host fd, and Wine's launcher forks `start.exe`, so even
the host PID must be discovered rather than taken from `GetCurrentProcessId()`.

Yama `ptrace_scope = 1`; pidfd_getfd only works for descendants (verified with a standalone
sibling-process probe: `pidfd_getfd -> 6`, write OK).

## 5. Verdict

- **On the stack that actually matters here (Proton-CachyOS 11.0 / system Wine 11.22): fd
  sharing cannot work.** `winevulkan` exposes neither fd device extension; vkd3d cannot enable
  them. Patching vkd3d alone is insufficient.
- **On GE-Proton11-14 it half works.** Memory fd export+import through patched vkd3d is proven,
  but (a) the fd number handed to the Windows app is a Wine-managed fd, so a native process
  cannot simply `pidfd_getfd` it, and (b) there is no `external_semaphore_fd`, so no GPU fence
  handoff. Zero-copy image sharing is therefore possible in principle only with a proper
  Wine-side fd handoff (wineserver fd duplication / SCM_RIGHTS translated through Wine) and a
  CPU-side SHM doorbell for pacing.
- No game runs were performed; no files outside `/tmp` were changed.

## 6. What Phase 2 would require

1. Rebuild/patch `winevulkan.dll.so` (from Wine/Proton sources) to advertise
   `VK_KHR_external_memory_fd` and `VK_KHR_external_semaphore_fd` and return true host fds
   (or add a Wine-native helper that converts Wine fds to host fds and passes them with
   SCM_RIGHTS). This is the hard blocker and must be solved first, per target Proton build.
2. Standardise the handle/sidecar protocol (GUID-tagged handles, namespaced shared file,
   generation counters, lifetime/close semantics) instead of the research `0xf0000000` tag.
3. Cross-process synchronisation: either semaphore fd import/export once (1) is fixed, or a
   SHM doorbell + explicit image-layout agreement (`VK_IMAGE_LAYOUT_GENERAL` / SHADER_READ_ONLY)
   plus queue-family ownership transfer.
4. Feed XeFG D3D12 output textures into the imported images and present them from the renderer's
   Vulkan swapchain; validate that the patched vkd3d still admits XeFG's SM 6.4 spoof and model
   port (the baseline log shows SM 6.8 and DX Ultimate are enabled by default).
5. Decide which Proton build to ship against; CachyOS Proton needs the winevulkan patch, GE
   needs only the fd-handoff + semaphore gaps closed.
