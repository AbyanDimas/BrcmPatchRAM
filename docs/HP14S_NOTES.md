# HP 14s-dq5xxx Patch Notes (BlueToolFixup v2.7.3-apfs1)

Branch: hp14s-2.7.3-apfs1 (based on acidanthera/BrcmPatchRAM eea2846; master 0b2ec47 keeps the earlier 2.7.2 SCO drain-voice clamp separately without overwriting it).
Target: HP Laptop 14s-dq5xxx, Realtek USB BT 0bda:b00c, macOS Sonoma 14.8.9 (23J631).

## Root cause (acidanthera/bugtracker#2575)

On Sonoma 14.8.9, /usr/sbin/bluetoothd is APFS-compressed (UF_COMPRESSED). BlueToolFixup patches offset 0x1867c0 inside compressed 16 KiB chunk [0x184000, 0x188000). When memory pressure evicts a neighbour page (e.g. 0x185000) while the patched page remains resident, refaulting fails APFS hash verification (apfs_announce_hash_mismatch / decmpfs error 94) and SIGBUS-crashes bluetoothd in a loop.

## Fix (PageGuard 2.7.3-apfs1)

- Tracks patched bluetoothd/BlueTool pages (32 slots, (vnode_t, vnode_vid, offset) + original and patched 4 KiB buffers).
- Hooks _vnode_pagein (only when vp && !upl): pre-evicts tracked neighbour pages in the same 64 KiB window via ubc_msync(..., UBC_INVALIDATE) outside IOLock with per-vnode re-entrancy guard.
- Hooks _cs_validate_page: restores original bytes before Apple's validator when a resident patched page is revalidated, then re-applies patches.
- Active on Sonoma and newer (>= KernelVersion::Sonoma), disabled in safe mode (-x). Escape hatches: -btlfxnoevict, -btlfxnorevalidate.

## Live verification (50-cycle refault stress + sleep/wake)

```text
PageGuardVersion="2.7.3-apfs1" PageGuardActive=Yes
PatchedPages=7 Evictions=4->56 EvictionErrors=0 Revalidations=0 RevalidationFailures=0
mincore: 1111 -> 1011 -> 1111 across 0x0ac000 x10, 0x184000 x20, 0x298000 x10, 0x778000 x10
Patched bytes intact: 0x0afc5b+6=eb, 0x1867c0=8x 90, 0x29aca1+6=eb
bluetoothd PID 159 intact; 0 hash_mismatch; 0 decmpfs error 94; 0 crashes
```

Binary SHA-256: 4836cd166e62776e40d33896791a054b084b43040b5f7932cbbb296d73dd10d3
Info.plist SHA-256: 1b0c6749698ec99ac6e36873efcf2f75c5d744247677a50cdf433c813774dfc6

## Notes for future sessions

- Pair with Lilu 1.7.3 (16384 B trampoline) when loading alongside AppleALC, WhateverXe, XeDRMFix, and HPCamFix.
- Do not overwrite hp14s-2.7.3-apfs1 with master (0b2ec47) unless porting the 2.7.2 SCO drain-voice clamp explicitly on top of PageGuard.
