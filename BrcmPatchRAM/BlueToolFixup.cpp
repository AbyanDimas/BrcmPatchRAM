//
//  BlueToolFixup.cpp
//  BrcmPatchRAM
//
//  Created by Dhinak G on 6/11/21.
//


#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_user.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/kern_version.hpp>
#include <Headers/kern_devinfo.hpp>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread_call.h>
#include <sys/ubc.h>
#include <sys/vnode.h>
#include "PageGuard.hpp"


#define MODULE_SHORT "btlfx"


static constexpr const char *kPageGuardVersion = "2.7.3-apfs1";
static void setupPageGuardService(IOService *service);

class EXPORT BlueToolFixup : public IOService {
    OSDeclareDefaultStructors(BlueToolFixup)
public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
};

OSDefineMetaClassAndStructors(BlueToolFixup, IOService)


IOService *BlueToolFixup::probe(IOService *provider, SInt32 *score) {
    return ADDPR(startSuccess) ? IOService::probe(provider, score) : nullptr;
}

bool BlueToolFixup::start(IOService *provider) {
    if (!IOService::start(provider)) {
        SYSLOG("init", "failed to start the parent");
        return false;
    }
    setProperty("VersionInfo", kextVersion);
    setProperty("PageGuardVersion", kPageGuardVersion);
    setupPageGuardService(this);
    registerService();
    
    return true;
}


#pragma mark - Patches

static const uint8_t kSkipUpdateFilePathOriginal[] = "/etc/bluetool/SkipBluetoothAutomaticFirmwareUpdate";
static const uint8_t kSkipUpdateFilePathPatched[]  = "/System/Library/CoreServices/boot.efi";


// Workaround 12.4 Beta 3+ bug where macOS may detect the Bluetooth chipset twice
// Once as internal, and second as an external dongle:
// 'ERROR -- Third Party Dongle has the same address as the internal module'
// Mainly applicable for BCM2046 and BCM2070 chipsets (BT2.1)
static const uint8_t kSkipAddressCheckOriginal[] =
{
    0x48, 0x89, 0xF3,             // mov    rbx, rsi
    0xE8, 0x00, 0x00, 0x00, 0x00, // call   <somewhere>
    0x85, 0xC0,                   // test   eax, eax
    0x74, 0x1D,                   // je
};

static const uint8_t kSkipAddressCheckPatched[] =
{
    0x48, 0x89, 0xF3,             // mov        rbx, rsi
    0xE8, 0x00, 0x00, 0x00, 0x00, // call       <somewhere>
    0x85, 0xC0,                   // test       eax, eax
    0x72, 0x1D,                   // jb short
};

static const uint8_t kSkipAddressCheckMask[] =
{
    0xFF, 0xFF, 0xFF,
    0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF,
    0xFF, 0xFF,
};

static const uint8_t kVendorCheckOriginal[] =
{
    0x81, 0xFA,              // cmp edx
    0x5C, 0x0A, 0x00, 0x00,  // Vendor BRCM,
    0x74                     // jnz short
};

static const uint8_t kVendorCheckPatched[] =
{
    0x81, 0xFA,              // cmp edx
    0x5C, 0x0A, 0x00, 0x00,  // Vendor BRCM,
    0xEB                     // jmp short
};

// Workaround for bugged chipset range check that
// doesn't consider 0 "THIRD_PARTY_DONGLE" as valid.
// This patch allows bluetooth to turn back on after the first power cycle.
// See https://github.com/acidanthera/BrcmPatchRAM/pull/18 for more details.
static const uint8_t kBadChipsetCheckOriginal[] =
{
    0x81, 0xF9,              // cmp ecx
    0xCF, 0x07, 0x00, 0x00,  // int 1999
    0x72                     // jb short
};

static const uint8_t kBadChipsetCheckPatched[] =
{
    0x81, 0xF9,              // cmp ecx
    0xCF, 0x07, 0x00, 0x00,  // int 1999
    0xEB                     // jmp short
};

static const uint8_t kBadChipsetCheckOriginal13_3[] =
{
    0x81, 0xF9,              // cmp ecx
    0x9E, 0x0F, 0x00, 0x00,  // int 3998
    0x77, 0x1A               // ja short
};

static const uint8_t kBadChipsetCheckPatched13_3[] =
{
    0x90, 0x90,
    0x90, 0x90, 0x90, 0x90,
    0x90, 0x90
};

static const uint8_t kSkipInternalControllerNVRAMCheck13_3[] =
{
    0x41, 0x80, 0x00, 0x01, // xor     r15b, 1
    0x75, 0x00,             // jnz     short
    0x84, 0xDB,             // test    bl, bl
    0x75, 0x00              // jnz     short
};

static const uint8_t kSkipInternalControllerNVRAMCheckMask13_3[] =
{
    0xFF, 0xFF, 0x00, 0xFF,
    0xFF, 0x00,
    0xFF, 0xFF,
    0xFF, 0x00
};

static const uint8_t kSkipInternalControllerNVRAMCheckPatched13_3[] =
{
    0x90, 0x90, 0x90, 0x90,
    0x90, 0x90,
    0x90, 0x90,
    0x90, 0x90
};

static const uint8_t kBadChipsetCheckOriginal15_4[] =
{
    0x81, 0xF9,              // cmp ecx
    0x6F, 0x17, 0x00, 0x00,  // int 5999
    0x77, 0x30               // ja short
};

static const uint8_t kBadChipsetCheckPatched15_4[] =
{
    0x90, 0x90,
    0x90, 0x90, 0x90, 0x90,
    0x90, 0x90
};

// Optional universal workaround for bluetoothd Read Clock failures.
// Many third-party Bluetooth controllers (like Intel) fail Apple's HCI_Read_Clock check.
// When connecting to modern Apple headphones with W1/H1/H2 chips (e.g., AirPods Pro 2),
// this causes bluetoothd to abort A2DP audio bring-up in the Fast-Connect reconnect path.
// This results in the infamous "connected but no sound" issue for these devices.
// See: https://github.com/OpenIntelWireless/IntelBluetoothFirmware/issues/462
// We patch the Fast-Connect A2DP gate to unconditionally force the success path.
// Activated by boot-arg -btlfxa2dpcheck

// Apple FastConnect A2DP reconnect gate.
// Replaces "test r14d, r14d; je" with "xor r14d, r14d; jmp" to
// unconditionally take the audio-publish path.

// macOS 14.x/15.x/16.x (Sonoma/Sequoia/Tahoe)
static const uint8_t kFastConnectA2DPGateOriginal14_0[] =
{
    0x45, 0x85, 0xF6,
    0x74, 0x25,
    0x48, 0x8D, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0x18
};

static const uint8_t kFastConnectA2DPGatePatched14_0[] =
{
    0x45, 0x31, 0xF6,
    0xEB, 0x25,
    0x48, 0x8D, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0x18
};

static const uint8_t kFastConnectA2DPGateMask14_0[] =
{
    0xFF, 0xFF, 0xFF,
    0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF
};

// macOS 12.x/13.x (Monterey/Ventura)
static const uint8_t kFastConnectA2DPGateOriginal12_0[] =
{
    0x85, 0xDB,
    0x74, 0x25,
    0x48, 0x8D, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0x18
};

static const uint8_t kFastConnectA2DPGatePatched12_0[] =
{
    0x31, 0xDB,
    0xEB, 0x25,
    0x48, 0x8D, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0x18
};

static const uint8_t kFastConnectA2DPGateMask12_0[] =
{
    0xFF, 0xFF,
    0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF
};

static bool shouldPatchBoardId = false;
static bool shouldPatchAddress = false;
static bool shouldPatchNvramCheck = false;
static bool shouldPatchA2DPCheck = false;
static bool loggedA2DPCheckMiss = false;

static constexpr size_t kBoardIdSize = sizeof("Mac-F60DEB81FF30ACF6");
static constexpr size_t kBoardIdSizeLegacy = sizeof("Mac-F22586C8");

static const char boardIdsWithUSBBluetooth[][kBoardIdSize] = {
    "Mac-F60DEB81FF30ACF6",
    "Mac-9F18E312C5C2BF0B",
    "Mac-937CB26E2E02BB01",
    "Mac-E43C1C25D4880AD6",
    "Mac-06F11FD93F0323C5",
    "Mac-06F11F11946D27C5",
    "Mac-A369DDC4E67F1C45",
    "Mac-FFE5EF870D7BA81A",
    "Mac-DB15BD556843C820",
    "Mac-B809C3757DA9BB8D",
    "Mac-65CE76090165799A",
    "Mac-4B682C642B45593E",
    "Mac-77F17D7DA9285301",
    "Mac-BE088AF8C5EB4FA2"
};

static mach_vm_address_t orig_cs_validate {};

#pragma mark - Kernel patching code

static inline bool searchAndPatch(const void *haystack, size_t haystackSize, const char *path, const void *needle, size_t findSize, const void *patch, size_t replaceSize) {
    if (!KernelPatcher::findAndReplace(const_cast<void *>(haystack), haystackSize, needle, findSize, patch, replaceSize))
        return false;
    DBGLOG(MODULE_SHORT, "found string to patch at %s!", path);
    return true;
}

template <size_t findSize, size_t replaceSize, typename T>
static inline bool searchAndPatch(const void *haystack, size_t haystackSize, const char *path, const T (&needle)[findSize], const T (&patch)[replaceSize]) {
    return searchAndPatch(haystack, haystackSize, path, needle, findSize * sizeof(T), patch, replaceSize * sizeof(T));
}

static inline bool searchAndPatchWithMask(const void *haystack, size_t haystackSize, const char *path, const void *needle, size_t findSize, const void *findMask, size_t findMaskSize, const void *patch, size_t replaceSize, const void *patchMask, size_t replaceMaskSize) {
    if (!KernelPatcher::findAndReplaceWithMask(const_cast<void *>(haystack), haystackSize, needle, findSize, findMask, findMaskSize, patch, replaceSize, patchMask, replaceMaskSize))
        return false;
    DBGLOG(MODULE_SHORT, "found string to patch at %s!", path);
    return true;
}

template <size_t findSize, size_t findMaskSize, size_t replaceSize, size_t replaceMaskSize, typename T>
static inline bool searchAndPatchWithMask(const void *haystack, size_t haystackSize, const char *path, const T (&needle)[findSize], const T (&findMask)[findMaskSize], const T (&patch)[replaceSize], const T (&patchMask)[replaceMaskSize]) {
    return searchAndPatchWithMask(haystack, haystackSize, path, needle, findSize * sizeof(T), findMask, findMaskSize * sizeof(T), patch, replaceSize * sizeof(T), patchMask, replaceMaskSize * sizeof(T));
}




static bool searchAndPatchNamedWithMask(const void *haystack, size_t haystackSize, const char *path, const char *name, const void *needle, size_t findSize, const void *findMask, size_t findMaskSize, const void *patch, size_t replaceSize, const void *patchMask, size_t replaceMaskSize) {
    if (!KernelPatcher::findAndReplaceWithMask(const_cast<void *>(haystack), haystackSize, needle, findSize, findMask, findMaskSize, patch, replaceSize, patchMask, replaceMaskSize))
        return false;

    SYSLOG(MODULE_SHORT, "[a2dpcheck] patched %s in %s", name, path);
    return true;
}

template <size_t findSize, size_t findMaskSize, size_t replaceSize, size_t replaceMaskSize, typename T>
static bool searchAndPatchNamedWithMask(const void *haystack, size_t haystackSize, const char *path, const char *name, const T (&needle)[findSize], const T (&findMask)[findMaskSize], const T (&patch)[replaceSize], const T (&patchMask)[replaceMaskSize]) {
    return searchAndPatchNamedWithMask(haystack, haystackSize, path, name, needle, findSize * sizeof(T), findMask, findMaskSize * sizeof(T), patch, replaceSize * sizeof(T), patchMask, replaceMaskSize * sizeof(T));
}


#pragma mark - Patched functions

static bool applyPatches(bool blueTool, const void *data, const char *path) {
    bool any = false;
    if (blueTool) {
        any |= searchAndPatch(data, PAGE_SIZE, path, kSkipUpdateFilePathOriginal, kSkipUpdateFilePathPatched);
        if (shouldPatchBoardId)
            any |= searchAndPatch(data, PAGE_SIZE, path, boardIdsWithUSBBluetooth[0], kBoardIdSize, BaseDeviceInfo::get().boardIdentifier, kBoardIdSize);
    } else {
        any |= searchAndPatch(data, PAGE_SIZE, path, kVendorCheckOriginal, kVendorCheckPatched);
        any |= searchAndPatch(data, PAGE_SIZE, path, kBadChipsetCheckOriginal, kBadChipsetCheckPatched);
        if (getKernelVersion() >= KernelVersion::Ventura && getKernelVersion() < KernelVersion::Sequoia)
            any |= searchAndPatch(data, PAGE_SIZE, path, kBadChipsetCheckOriginal13_3, kBadChipsetCheckPatched13_3);
        if (getKernelVersion() >= KernelVersion::Sequoia)
            any |= searchAndPatch(data, PAGE_SIZE, path, kBadChipsetCheckOriginal15_4, kBadChipsetCheckPatched15_4);
        if (shouldPatchNvramCheck)
            any |= searchAndPatchWithMask(data, PAGE_SIZE, path, kSkipInternalControllerNVRAMCheck13_3, sizeof(kSkipInternalControllerNVRAMCheck13_3), kSkipInternalControllerNVRAMCheckMask13_3, sizeof(kSkipInternalControllerNVRAMCheckMask13_3), kSkipInternalControllerNVRAMCheckPatched13_3, sizeof(kSkipInternalControllerNVRAMCheckPatched13_3), nullptr, 0);
        if (shouldPatchBoardId)
            any |= searchAndPatch(data, PAGE_SIZE, path, boardIdsWithUSBBluetooth[0], kBoardIdSize, BaseDeviceInfo::get().boardIdentifier, kBoardIdSize);
        if (shouldPatchAddress)
            any |= searchAndPatchWithMask(data, PAGE_SIZE, path, kSkipAddressCheckOriginal, kSkipAddressCheckMask, kSkipAddressCheckPatched, kSkipAddressCheckMask);
        if (shouldPatchA2DPCheck) {
            bool patched = false;

            // macOS 14.x/15.x/26.x (Sonoma/Sequoia/Tahoe) pattern
            if (getKernelVersion() >= KernelVersion::Sonoma) {
                patched |= searchAndPatchNamedWithMask(data, PAGE_SIZE, path, "fast-connect A2DP BT-clock gate (macOS 14+)", kFastConnectA2DPGateOriginal14_0, kFastConnectA2DPGateMask14_0, kFastConnectA2DPGatePatched14_0, kFastConnectA2DPGateMask14_0);
            }
            // macOS 12.x/13.x (Monterey/Ventura) pattern
            else if (getKernelVersion() >= KernelVersion::Monterey) {
                patched |= searchAndPatchNamedWithMask(data, PAGE_SIZE, path, "fast-connect A2DP BT-clock gate (macOS 12/13)", kFastConnectA2DPGateOriginal12_0, kFastConnectA2DPGateMask12_0, kFastConnectA2DPGatePatched12_0, kFastConnectA2DPGateMask12_0);
            }

            if (!patched && !loggedA2DPCheckMiss) {
                loggedA2DPCheckMiss = true;
                SYSLOG(MODULE_SHORT, "[a2dpcheck] enabled for bluetoothd, but no known FastConnect Gate pattern was seen yet");
            }
            any |= patched;
        }
    }
    return any;
}

#pragma mark - APFS compressed-chunk page guard (acidanthera/bugtracker#2575)

static constexpr size_t kTrackedStorageSize = (PageGuard::kMaxTrackedPages * 2 + 1) * PAGE_SIZE;

struct PagePayload {
    uint8_t *original;
    uint8_t *patched;
};

static PageGuard::SelectionTable gSelection {};
static PagePayload gPayloads[PageGuard::kMaxTrackedPages] {};
static size_t gTrackedCount = 0; // atomic fast-path mirror of gSelection.count
static IOLock *gTrackedLock = nullptr;
static uint8_t *gTrackedStorage = nullptr;
static uint8_t *gScratchPage = nullptr;
static vnode_t gInvalidatingNode = nullptr;

static bool gEvictionEnabled = false;
static bool gRevalidationEnabled = false;

static uint32_t gEvictionCount = 0;
static uint32_t gEvictionErrors = 0;
static uint32_t gRevalidationCount = 0;
static uint32_t gRevalidationFailures = 0;
static bool gEvictionLogged = false;
static bool gRevalidationLogged = false;
static thread_call_t gPublishCall = nullptr;

using t_ubc_msync = errno_t (*)(vnode_t, off_t, off_t, off_t *, int);
using t_vnode_vid = uint32_t (*)(vnode_t);
static t_ubc_msync fn_ubc_msync = nullptr;
static t_vnode_vid fn_vnode_vid = nullptr;
static mach_vm_address_t orig_vnode_pagein {};

static void publishPageGuardCounters(thread_call_param_t ctx, thread_call_param_t) {
    auto *self = static_cast<IOService *>(ctx);
    if (!self)
        return;
    self->setProperty("PageGuardActive", (gEvictionEnabled || gRevalidationEnabled) ? kOSBooleanTrue : kOSBooleanFalse);
    self->setProperty("PageGuardEviction", gEvictionEnabled ? kOSBooleanTrue : kOSBooleanFalse);
    self->setProperty("PageGuardRevalidation", gRevalidationEnabled ? kOSBooleanTrue : kOSBooleanFalse);
    self->setProperty("PatchedPages", static_cast<unsigned long long>(__atomic_load_n(&gTrackedCount, __ATOMIC_RELAXED)), 32);
    self->setProperty("Evictions", static_cast<unsigned long long>(__atomic_load_n(&gEvictionCount, __ATOMIC_RELAXED)), 32);
    self->setProperty("EvictionErrors", static_cast<unsigned long long>(__atomic_load_n(&gEvictionErrors, __ATOMIC_RELAXED)), 32);
    self->setProperty("Revalidations", static_cast<unsigned long long>(__atomic_load_n(&gRevalidationCount, __ATOMIC_RELAXED)), 32);
    self->setProperty("RevalidationFailures", static_cast<unsigned long long>(__atomic_load_n(&gRevalidationFailures, __ATOMIC_RELAXED)), 32);
}

static void schedulePageGuardPublish() {
    auto call = __atomic_load_n(&gPublishCall, __ATOMIC_ACQUIRE);
    if (call != nullptr)
        thread_call_enter(call);
}

static void setupPageGuardService(IOService *service) {
    if (!service)
        return;
    auto call = thread_call_allocate(publishPageGuardCounters, service);
    if (call != nullptr) {
        service->retain(); // service lives until shutdown
        __atomic_store_n(&gPublishCall, call, __ATOMIC_RELEASE);
        schedulePageGuardPublish();
    }
}

static void freePageGuardTracking() {
    if (gTrackedLock != nullptr) {
        IOLockFree(gTrackedLock);
        gTrackedLock = nullptr;
    }
    if (gTrackedStorage != nullptr) {
        IOFree(gTrackedStorage, kTrackedStorageSize);
        gTrackedStorage = nullptr;
        gScratchPage = nullptr;
    }
}

static bool recordTrackedPage(vnode_t vp, uint32_t vid, off_t offset, const uint8_t *original, const uint8_t *patched) {
    size_t slot = 0;
    bool isNew = false;
    if (!gSelection.selectSlot(vp, vid, static_cast<uint64_t>(offset), &slot, &isNew))
        return false;
    memcpy(gPayloads[slot].original, original, PAGE_SIZE);
    memcpy(gPayloads[slot].patched, patched, PAGE_SIZE);
    __atomic_store_n(&gSelection.entries[slot].vp, vp, __ATOMIC_RELEASE);
    if (isNew)
        __atomic_store_n(&gTrackedCount, gSelection.count, __ATOMIC_RELEASE);
    return isNew;
}

static void evictPatchedNeighbours(vnode_t vp, vm_object_offset_t start, upl_size_t size, upl_offset_t required) {
    const size_t count = __atomic_load_n(&gTrackedCount, __ATOMIC_ACQUIRE);
    bool ours = false;
    for (size_t i = 0; i < count && !ours; ++i)
        ours = (__atomic_load_n(&gSelection.entries[i].vp, __ATOMIC_RELAXED) == vp);
    if (!ours)
        return;

    const uint32_t vid = fn_vnode_vid(vp);
    uint64_t victims[PageGuard::kMaxTrackedPages];
    size_t victimCount = 0;

    IOLockLock(gTrackedLock);
    if (gInvalidatingNode != vp) {
        victimCount = gSelection.selectNeighbours(vp, vid, start, size, required, victims, PageGuard::kMaxTrackedPages);
        if (victimCount > 0)
            gInvalidatingNode = vp;
    }
    IOLockUnlock(gTrackedLock);

    if (victimCount == 0)
        return;

    // Never call ubc_msync while holding gTrackedLock.
    for (size_t i = 0; i < victimCount; ++i) {
        const off_t off = static_cast<off_t>(victims[i]);
        const errno_t err = fn_ubc_msync(vp, off, off + PAGE_SIZE, nullptr, UBC_INVALIDATE);
        if (err == 0)
            __atomic_fetch_add(&gEvictionCount, 1U, __ATOMIC_RELAXED);
        else
            __atomic_fetch_add(&gEvictionErrors, 1U, __ATOMIC_RELAXED);
        if (!__atomic_exchange_n(&gEvictionLogged, true, __ATOMIC_RELAXED))
            SYSLOG(MODULE_SHORT, "evicted patched page 0x%llx before pagein 0x%llx+0x%x req=0x%x (err %d)",
                   static_cast<unsigned long long>(off), static_cast<unsigned long long>(start),
                   size, required, err);
    }

    IOLockLock(gTrackedLock);
    if (gInvalidatingNode == vp)
        gInvalidatingNode = nullptr;
    IOLockUnlock(gTrackedLock);
    schedulePageGuardPublish();
}

static int patched_vnode_pagein(vnode_t vp, upl_t upl, upl_offset_t upl_offset, vm_object_offset_t f_offset, upl_size_t size, int flags, int *errorp) {
    // Only pre-evict when XNU passed a NULL UPL (filesystem has not collected pages yet).
    if (vp != nullptr && upl == nullptr && __atomic_load_n(&gTrackedCount, __ATOMIC_RELAXED) != 0)
        evictPatchedNeighbours(vp, f_offset, size, upl_offset);
    return FunctionCast(patched_vnode_pagein, orig_vnode_pagein)(vp, upl, upl_offset, f_offset, size, flags, errorp);
}

static void patched_cs_validate_page(vnode_t vp, memory_object_t pager, memory_object_offset_t page_offset, const void *data, int *validated_p, int *tainted_p, int *nx_p) {
    char path[PATH_MAX];
    int pathlen = PATH_MAX;
    static constexpr size_t dirLength = sizeof("/usr/sbin/")-1;
    bool target = false;
    bool blueTool = false;
    if (data != nullptr && vp != nullptr && vn_getpath(vp, path, &pathlen) == 0 && UNLIKELY(strncmp(path, "/usr/sbin/", dirLength) == 0)) {
        blueTool = (strcmp(path + dirLength, "BlueTool") == 0);
        target = blueTool || (strcmp(path + dirLength, "bluetoothd") == 0);
    }
    if (!target) {
        FunctionCast(patched_cs_validate_page, orig_cs_validate)(vp, pager, page_offset, data, validated_p, tainted_p, nx_p);
        return;
    }

    IOLock *lock = gTrackedLock;
    if (lock == nullptr) {
        FunctionCast(patched_cs_validate_page, orig_cs_validate)(vp, pager, page_offset, data, validated_p, tainted_p, nx_p);
        applyPatches(blueTool, data, path);
        return;
    }

    bool revalidated = false;
    bool failed = false;
    bool isNew = false;

    IOLockLock(lock);
    const uint32_t vid = fn_vnode_vid(vp);
    if (gRevalidationEnabled) {
        for (size_t i = 0; i < gSelection.count; ++i) {
            const auto &e = gSelection.entries[i];
            if (e.vp == vp && e.vid == vid && e.offset == static_cast<uint64_t>(page_offset) &&
                memcmp(data, gPayloads[i].patched, PAGE_SIZE) == 0) {
                memcpy(const_cast<void *>(data), gPayloads[i].original, PAGE_SIZE);
                revalidated = true;
                break;
            }
        }
    }
    memcpy(gScratchPage, data, PAGE_SIZE);
    FunctionCast(patched_cs_validate_page, orig_cs_validate)(vp, pager, page_offset, data, validated_p, tainted_p, nx_p);
    const bool patched = applyPatches(blueTool, data, path);
    if (revalidated) {
        __atomic_fetch_add(&gRevalidationCount, 1U, __ATOMIC_RELAXED);
        failed = !(validated_p != nullptr && *validated_p) || (tainted_p != nullptr && *tainted_p);
        if (failed)
            __atomic_fetch_add(&gRevalidationFailures, 1U, __ATOMIC_RELAXED);
    }
    if (patched)
        isNew = recordTrackedPage(vp, vid, static_cast<off_t>(page_offset), gScratchPage, static_cast<const uint8_t *>(data));
    IOLockUnlock(lock);

    if (revalidated && !__atomic_exchange_n(&gRevalidationLogged, true, __ATOMIC_RELAXED))
        SYSLOG(MODULE_SHORT, "revalidated patched page 0x%llx of %s with original bytes (%s)",
               static_cast<unsigned long long>(page_offset), path, failed ? "FAILED" : "ok");
    if (revalidated || isNew)
        schedulePageGuardPublish();
}

static void setupPageProtection(KernelPatcher &patcher) {
    if (checkKernelArgument("-x")) {
        SYSLOG(MODULE_SHORT, "page guard disabled in safe mode");
        return;
    }
    gEvictionEnabled = !checkKernelArgument("-btlfxnoevict");
    gRevalidationEnabled = !checkKernelArgument("-btlfxnorevalidate");

    fn_vnode_vid = reinterpret_cast<t_vnode_vid>(patcher.solveSymbol(KernelPatcher::KernelID, "_vnode_vid"));
    if (fn_vnode_vid == nullptr) {
        patcher.clearError();
        SYSLOG(MODULE_SHORT, "failed to resolve _vnode_vid, page guard disabled");
        gEvictionEnabled = false;
        gRevalidationEnabled = false;
        return;
    }
    if (gEvictionEnabled) {
        fn_ubc_msync = reinterpret_cast<t_ubc_msync>(patcher.solveSymbol(KernelPatcher::KernelID, "_ubc_msync"));
        if (fn_ubc_msync == nullptr) {
            patcher.clearError();
            SYSLOG(MODULE_SHORT, "failed to resolve _ubc_msync, eviction disabled");
            gEvictionEnabled = false;
        }
    }
    if (!gEvictionEnabled && !gRevalidationEnabled) {
        SYSLOG(MODULE_SHORT, "page guard: eviction=0 revalidation=0");
        return;
    }

    gTrackedLock = IOLockAlloc();
    gTrackedStorage = static_cast<uint8_t *>(IOMalloc(kTrackedStorageSize));
    if (gTrackedLock == nullptr || gTrackedStorage == nullptr) {
        SYSLOG(MODULE_SHORT, "failed to allocate page guard table, disabled");
        freePageGuardTracking();
        gEvictionEnabled = false;
        gRevalidationEnabled = false;
        return;
    }
    bzero(gTrackedStorage, kTrackedStorageSize);
    for (size_t i = 0; i < PageGuard::kMaxTrackedPages; ++i) {
        gPayloads[i].original = gTrackedStorage + (2 * i) * PAGE_SIZE;
        gPayloads[i].patched = gTrackedStorage + (2 * i + 1) * PAGE_SIZE;
    }
    gScratchPage = gTrackedStorage + 2 * PageGuard::kMaxTrackedPages * PAGE_SIZE;

    if (gEvictionEnabled) {
        KernelPatcher::RouteRequest pageinRoute("_vnode_pagein", patched_vnode_pagein, orig_vnode_pagein);
        if (!patcher.routeMultipleLong(KernelPatcher::KernelID, &pageinRoute, 1)) {
            patcher.clearError();
            SYSLOG(MODULE_SHORT, "failed to route _vnode_pagein, eviction disabled");
            gEvictionEnabled = false;
            if (!gRevalidationEnabled)
                freePageGuardTracking();
        }
    }
    SYSLOG(MODULE_SHORT, "page guard active: eviction=%d revalidation=%d chunk=0x%llx slots=%zu",
           gEvictionEnabled, gRevalidationEnabled,
           static_cast<unsigned long long>(PageGuard::kChunkSize), PageGuard::kMaxTrackedPages);
    schedulePageGuardPublish();
}


#pragma mark - Patches on start/stop

static void pluginStart() {
    SYSLOG(MODULE_SHORT, "start");
    // There is no point in routing cs_validate_range, because this kext should only be running on Monterey+
    if (getKernelVersion() < KernelVersion::Monterey)
        return;
    lilu.onPatcherLoadForce([](void *user, KernelPatcher &patcher) {
        if (getKernelVersion() >= KernelVersion::Sonoma) {
            shouldPatchBoardId = checkKernelArgument("-btlfxboardid");
        } else {
            auto boardId = BaseDeviceInfo::get().boardIdentifier;
            auto boardIdSize = strlen(boardId) + 1;
            shouldPatchBoardId = boardIdSize == kBoardIdSize || boardIdSize == kBoardIdSizeLegacy;
            if (shouldPatchBoardId)
                for (size_t i = 0; i < arrsize(boardIdsWithUSBBluetooth); i++)
                    if (strcmp(boardIdsWithUSBBluetooth[i], boardId) == 0) {
                        shouldPatchBoardId = false;
                        break;
                    }
        }
        if ((getKernelVersion() == KernelVersion::Monterey && getKernelMinorVersion() >= 5) || getKernelVersion() > KernelVersion::Monterey)
            // 12.4 Beta 3+, XNU 21.5
            shouldPatchAddress = checkKernelArgument("-btlfxallowanyaddr");
        if (getKernelVersion() <= KernelVersion::Sonoma)
            shouldPatchNvramCheck = checkKernelArgument("-btlfxnvramcheck");
        shouldPatchA2DPCheck = checkKernelArgument("-btlfxa2dpcheck");
        if (shouldPatchA2DPCheck)
            SYSLOG(MODULE_SHORT, "[a2dpcheck] bluetoothd Read Clock workaround enabled (fast-connect A2DP bypass)");
        // Route _vnode_pagein before _cs_validate_page; if setup fails, fall back cleanly.
        if (getKernelVersion() >= KernelVersion::Sonoma)
            setupPageProtection(patcher);
        KernelPatcher::RouteRequest csRoute = KernelPatcher::RouteRequest("_cs_validate_page", patched_cs_validate_page, orig_cs_validate);
        if (!patcher.routeMultipleLong(KernelPatcher::KernelID, &csRoute, 1))
            SYSLOG(MODULE_SHORT, "failed to route cs validation pages");
    });
}

// Boot args.
static const char *bootargOff[] {
    "-btlfxoff"
};
static const char *bootargDebug[] {
    "-btlfxdbg"
};
static const char *bootargBeta[] {
    "-btlfxbeta"
};

// Plugin configuration.
PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal | LiluAPI::AllowInstallerRecovery | LiluAPI::AllowSafeMode,
    bootargOff,
    arrsize(bootargOff),
    bootargDebug,
    arrsize(bootargDebug),
    bootargBeta,
    arrsize(bootargBeta),
    KernelVersion::Monterey,
    KernelVersion::Tahoe,
    pluginStart
};
