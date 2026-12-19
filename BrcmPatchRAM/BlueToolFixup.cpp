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


#define MODULE_SHORT "btlfx"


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

// Enable WBS (mSBC 16 kHz) for third-party controllers (chipset == 0).
// Matches supportsWBS() prologue and forces `return true` (`mov al, 1; ret`).
static const uint8_t kWbsSupportOriginal14_0[] =
{
    0x55, 0x48, 0x89, 0xE5,             // push rbp; mov rbp, rsp
    0xE8, 0x00, 0x00, 0x00, 0x00,       // call getControllerConfig
    0x8B, 0x88, 0xC4, 0x02, 0x00, 0x00, // mov ecx, [rax + 0x2c4]
    0x8D, 0x41, 0xFF,                   // lea eax, [rcx - 1]
    0x3D, 0xCE, 0x07, 0x00, 0x00        // cmp eax, 1998
};

static const uint8_t kWbsSupportMask14_0[] =
{
    0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF
};

static const uint8_t kWbsSupportPatched14_0[] =
{
    0xB0, 0x01, 0xC3,                   // mov al, 1; ret
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00
};

static const uint8_t kWbsSupportPatchMask14_0[] =
{
    0xFF, 0xFF, 0xFF,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00
};

// Native controller display strings/LUT (cosmetic only; does not alter HCI transport or VSC paths).
static const uint8_t kNativeChipsetOriginal[] =
    "\0THIRD_PARTY_DONGLE";

static const uint8_t kNativeChipsetPatched[] =
{
    '\0', 'B', 'C', 'M', '_', '4', '3', '6', '4', 'B', '3',
    '\0', '\0', '\0', '\0', '\0', '\0', '\0', '\0', '\0'
};

static_assert(sizeof(kNativeChipsetOriginal) == sizeof(kNativeChipsetPatched), "chipset patch size mismatch");

static const uint8_t kNativeTransportOriginal14_0[] =
{
    0x0F, 0x94, 0xC4,                               // sete spl
    0xC1, 0xE0, 0x03,                               // shl eax, 3
    0x48, 0xBA, 0x04, 0x03, 0x03, 0x03, 0x03, 0x03, 0x01, 0x02, // movabs rdx, 0x0201030303030304 (USB=4 -> PCIe=2)
    0x89, 0xC1,                                     // mov ecx, eax
    0x48, 0xD3, 0xEA                                // shr rdx, cl
};

static const uint8_t kNativeTransportPatched14_0[] =
{
    0x0F, 0x94, 0xC4,
    0xC1, 0xE0, 0x03,
    0x48, 0xBA, 0x02, 0x03, 0x03, 0x03, 0x03, 0x03, 0x01, 0x02, // USB slot (0) -> 0x02 (PCIe)
    0x89, 0xC1,
    0x48, 0xD3, 0xEA
};

// Clamp fAudioBytesOutstanding (uint16_t) to 0 when fAudioBytesOutstanding < fAudioBufferSize
// instead of underflowing to ~65,476 and cascading into MAX_VOICE_SIZE_IN_BYTES faults.
static const uint8_t kScoUnderflowClampOriginal14_0[] =
{
    0x44, 0x0F, 0xB7, 0xBB, 0x02, 0x01, 0x00, 0x00, // movzwl r15d, [rbx + 0x102]
    0x41, 0x0F, 0xB7, 0xCF,                         // movzwl ecx, r15w
    0x4C, 0x8B, 0xA3, 0xF0, 0x00, 0x00, 0x00,       // mov r12, [rbx + 0xf0]
    0x84, 0xC0,                                     // test al, al
    0x74, 0x0A,                                     // je +10 (skip clamp)
    0x49, 0x39, 0xCC,                               // cmp r12, rcx
    0x76, 0x29,                                     // jbe +41
    0x45, 0x31, 0xFF,                               // xor r15d, r15d
    0xEB, 0x27                                      // jmp +39
};

static const uint8_t kScoUnderflowClampPatched14_0[] =
{
    0x44, 0x0F, 0xB7, 0xBB, 0x02, 0x01, 0x00, 0x00,
    0x41, 0x0F, 0xB7, 0xCF,
    0x4C, 0x8B, 0xA3, 0xF0, 0x00, 0x00, 0x00,
    0x84, 0xC0,
    0x90, 0x90,                                     // nop; nop (always use Apple's 0-clamp path)
    0x49, 0x39, 0xCC,
    0x76, 0x29,
    0x45, 0x31, 0xFF,
    0xEB, 0x27
};

// Clamp fAudioBytesOutstanding (uint16_t at +0xea) to 0 when fAudioBytesOutstanding
// < fAudioBufferSize (+0xd8) in drain-controller-voice path (0x293412 on Sonoma 23J631).
// Prevents uint16_t underflow to ~65,512 and cascading MAX_VOICE_SIZE_IN_BYTES faults
// in both CVSD and mSBC modes.
static const uint8_t kScoUnderflowClampDrainOriginal14_0[] =
{
    0x44, 0x0F, 0xB7, 0xBB, 0xEA, 0x00, 0x00, 0x00, // movzwl r15d, [rbx + 0xea]
    0x4D, 0x85, 0xFF,                               // test r15, r15
    0x74, 0x5B,                                     // je +0x5b
    0x4C, 0x8B, 0xA3, 0xD8, 0x00, 0x00, 0x00,       // mov r12, [rbx + 0xd8]
    0x4D, 0x39, 0xFC,                               // cmp r12, r15
    0x76, 0x1F,                                     // jbe +0x1f (subl %r12d, %r15d)
    0x48, 0x8D, 0x05, 0x00, 0x00                    // leaq rip+..., %rax (fault log)
};

static const uint8_t kScoUnderflowClampDrainMask14_0[] =
{
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF,
    0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF,
    0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0x00, 0x00
};

static const uint8_t kScoUnderflowClampDrainPatched14_0[] =
{
    0x44, 0x0F, 0xB7, 0xBB, 0xEA, 0x00, 0x00, 0x00,
    0x4D, 0x85, 0xFF,
    0x74, 0x5B,
    0x4C, 0x8B, 0xA3, 0xD8, 0x00, 0x00, 0x00,
    0x4D, 0x39, 0xFC,
    0x76, 0x1F,
    0x45, 0x31, 0xFF,                               // xorl %r15d, %r15d
    0xEB, 0x1D                                      // jmp +0x1d -> movw %r15w, 0xea(%rbx)
};

static const uint8_t kScoUnderflowClampDrainPatchMask14_0[] =
{
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00,
    0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF
};

// Exclude USB Miscellaneous/Composite class 0xEF (e.g. integrated UVC webcams)
// from bluetoothd's external USB controller scan (mask 0x80008001 -> 0x80000001),
// leaving 0xE0 (Wireless Controller) and 0xFF (Vendor-Specific) intact.
static const uint8_t kExcludeUvcFoundDongleOriginal14_0[] =
{
    0xB9, 0x20, 0xFF, 0xFF, 0xFF,       // mov ecx, -224 (0xffffff20)
    0x01, 0xC8,                         // add eax, ecx
    0x83, 0xF8, 0x1F,                   // cmp eax, 31
    0x4C, 0x8D, 0x65, 0xD0,             // lea r12, [rbp - 0x30]
    0x0F, 0x87, 0x00, 0x00, 0x00, 0x00, // ja <rel32>
    0xB9, 0x01, 0x80, 0x00, 0x80,       // mov ecx, 0x80008001
    0x0F, 0xA3, 0xC1                    // bt ecx, eax
};

static const uint8_t kExcludeUvcFoundDongleMask14_0[] =
{
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF,
    0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF
};

static const uint8_t kExcludeUvcFoundDonglePatched14_0[] =
{
    0xB9, 0x20, 0xFF, 0xFF, 0xFF,
    0x01, 0xC8,
    0x83, 0xF8, 0x1F,
    0x4C, 0x8D, 0x65, 0xD0,
    0x0F, 0x87, 0x00, 0x00, 0x00, 0x00,
    0xB9, 0x01, 0x00, 0x00, 0x80,       // mov ecx, 0x80000001 (exclude 0xEF)
    0x0F, 0xA3, 0xC1
};

static const uint8_t kExcludeUvcGetIdOriginal14_0[] =
{
    0xB9, 0x20, 0xFF, 0xFF, 0xFF,       // mov ecx, -224
    0x01, 0xC8,                         // add eax, ecx
    0x83, 0xF8, 0x1F,                   // cmp eax, 31
    0x4C, 0x8D, 0xA5, 0x28, 0xFF, 0xFF, 0xFF, // lea r12, [rbp - 0xd8]
    0x0F, 0x87, 0x00, 0x00, 0x00, 0x00, // ja <rel32>
    0xB9, 0x01, 0x80, 0x00, 0x80,       // mov ecx, 0x80008001
    0x0F, 0xA3, 0xC1                    // bt ecx, eax
};

static const uint8_t kExcludeUvcGetIdMask14_0[] =
{
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF,
    0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF
};

static const uint8_t kExcludeUvcGetIdPatched14_0[] =
{
    0xB9, 0x20, 0xFF, 0xFF, 0xFF,
    0x01, 0xC8,
    0x83, 0xF8, 0x1F,
    0x4C, 0x8D, 0xA5, 0x28, 0xFF, 0xFF, 0xFF,
    0x0F, 0x87, 0x00, 0x00, 0x00, 0x00,
    0xB9, 0x01, 0x00, 0x00, 0x80,       // mov ecx, 0x80000001 (exclude 0xEF)
    0x0F, 0xA3, 0xC1
};

static const uint8_t kExcludeUvcPatchMask14_0[] =
{
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xFF, 0x00, 0x00,
    0x00, 0x00, 0x00
};

static const uint8_t kExcludeUvcGetIdPatchMask14_0[] =
{
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00,
    0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xFF, 0x00, 0x00,
    0x00, 0x00, 0x00
};

static bool shouldPatchBoardId = false;
static bool shouldPatchAddress = false;
static bool shouldPatchNvramCheck = false;
static bool shouldPatchA2DPCheck = false;
static bool shouldPatchWbsSupport = false;
static bool shouldPatchScoClamp = false;
static bool shouldPatchNativeDisplay = false;
static bool shouldPatchExcludeUvcClass = false;
static bool loggedA2DPCheckMiss = false;
static bool loggedWbsPatch = false;
static bool loggedScoClampPatch = false;
static bool loggedScoClampDrainPatch = false;
static bool loggedNativeChipsetPatch = false;
static bool loggedNativeTransportPatch = false;
static bool loggedNvramBypassPatch = false;
static bool loggedExcludeUvcFound = false;
static bool loggedExcludeUvcGetId = false;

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

static inline void searchAndPatch(const void *haystack, size_t haystackSize, const char *path, const void *needle, size_t findSize, const void *patch, size_t replaceSize) {
    if (KernelPatcher::findAndReplace(const_cast<void *>(haystack), haystackSize, needle, findSize, patch, replaceSize))
        DBGLOG(MODULE_SHORT, "found string to patch at %s!", path);
}

template <size_t findSize, size_t replaceSize, typename T>
static inline void searchAndPatch(const void *haystack, size_t haystackSize, const char *path, const T (&needle)[findSize], const T (&patch)[replaceSize]) {
    searchAndPatch(haystack, haystackSize, path, needle, findSize * sizeof(T), patch, replaceSize * sizeof(T));
}

static inline void searchAndPatchWithMask(const void *haystack, size_t haystackSize, const char *path, const void *needle, size_t findSize, const void *findMask, size_t findMaskSize, const void *patch, size_t replaceSize, const void *patchMask, size_t replaceMaskSize) {
    if (KernelPatcher::findAndReplaceWithMask(const_cast<void *>(haystack), haystackSize, needle, findSize, findMask, findMaskSize, patch, replaceSize, patchMask, replaceMaskSize))
        DBGLOG(MODULE_SHORT, "found string to patch at %s!", path);
}

template <size_t findSize, size_t findMaskSize, size_t replaceSize, size_t replaceMaskSize, typename T>
static inline void searchAndPatchWithMask(const void *haystack, size_t haystackSize, const char *path, const T (&needle)[findSize], const T (&findMask)[findMaskSize], const T (&patch)[replaceSize], const T (&patchMask)[replaceMaskSize]) {
    searchAndPatchWithMask(haystack, haystackSize, path, needle, findSize * sizeof(T), findMask, findMaskSize * sizeof(T), patch, replaceSize * sizeof(T), patchMask, replaceMaskSize * sizeof(T));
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

static void patched_cs_validate_page(vnode_t vp, memory_object_t pager, memory_object_offset_t page_offset, const void *data, int *validated_p, int *tainted_p, int *nx_p) {
    char path[PATH_MAX];
    int pathlen = PATH_MAX;
    FunctionCast(patched_cs_validate_page, orig_cs_validate)(vp, pager, page_offset, data, validated_p, tainted_p, nx_p);
    static constexpr size_t dirLength = sizeof("/usr/sbin/")-1;
    if (vn_getpath(vp, path, &pathlen) == 0 && UNLIKELY(strncmp(path, "/usr/sbin/", dirLength) == 0)) {
        if (strcmp(path + dirLength, "BlueTool") == 0) {
            searchAndPatch(data, PAGE_SIZE, path, kSkipUpdateFilePathOriginal, kSkipUpdateFilePathPatched);
            if (shouldPatchBoardId)
                searchAndPatch(data, PAGE_SIZE, path, boardIdsWithUSBBluetooth[0], kBoardIdSize, BaseDeviceInfo::get().boardIdentifier, kBoardIdSize);
        }
        else if (strcmp(path + dirLength, "bluetoothd") == 0) {
            searchAndPatch(data, PAGE_SIZE, path, kVendorCheckOriginal, kVendorCheckPatched);
            searchAndPatch(data, PAGE_SIZE, path, kBadChipsetCheckOriginal, kBadChipsetCheckPatched);
            if (getKernelVersion() >= KernelVersion::Ventura && getKernelVersion() < KernelVersion::Sequoia)
                searchAndPatch(data, PAGE_SIZE, path, kBadChipsetCheckOriginal13_3, kBadChipsetCheckPatched13_3);
            if (getKernelVersion() >= KernelVersion::Sequoia)
                searchAndPatch(data, PAGE_SIZE, path, kBadChipsetCheckOriginal15_4, kBadChipsetCheckPatched15_4);
            if (shouldPatchNvramCheck) {
                if (KernelPatcher::findAndReplaceWithMask(const_cast<void *>(data), PAGE_SIZE, kSkipInternalControllerNVRAMCheck13_3, sizeof(kSkipInternalControllerNVRAMCheck13_3), kSkipInternalControllerNVRAMCheckMask13_3, sizeof(kSkipInternalControllerNVRAMCheckMask13_3), kSkipInternalControllerNVRAMCheckPatched13_3, sizeof(kSkipInternalControllerNVRAMCheckPatched13_3), nullptr, 0) && !loggedNvramBypassPatch) {
                    loggedNvramBypassPatch = true;
                    SYSLOG(MODULE_SHORT, "[nvram] bypassed bluetoothExternalDongleFailed check in %s", path);
                }
            }
            if (shouldPatchExcludeUvcClass && getKernelVersion() >= KernelVersion::Sonoma) {
                if (KernelPatcher::findAndReplaceWithMask(const_cast<void *>(data), PAGE_SIZE, kExcludeUvcFoundDongleOriginal14_0, sizeof(kExcludeUvcFoundDongleOriginal14_0), kExcludeUvcFoundDongleMask14_0, sizeof(kExcludeUvcFoundDongleMask14_0), kExcludeUvcFoundDonglePatched14_0, sizeof(kExcludeUvcFoundDonglePatched14_0), kExcludeUvcPatchMask14_0, sizeof(kExcludeUvcPatchMask14_0)) && !loggedExcludeUvcFound) {
                    loggedExcludeUvcFound = true;
                    SYSLOG(MODULE_SHORT, "[uvc] excluded class 0xEF from Found_USB_Dongle");
                }
                if (KernelPatcher::findAndReplaceWithMask(const_cast<void *>(data), PAGE_SIZE, kExcludeUvcGetIdOriginal14_0, sizeof(kExcludeUvcGetIdOriginal14_0), kExcludeUvcGetIdMask14_0, sizeof(kExcludeUvcGetIdMask14_0), kExcludeUvcGetIdPatched14_0, sizeof(kExcludeUvcGetIdPatched14_0), kExcludeUvcGetIdPatchMask14_0, sizeof(kExcludeUvcGetIdPatchMask14_0)) && !loggedExcludeUvcGetId) {
                    loggedExcludeUvcGetId = true;
                    SYSLOG(MODULE_SHORT, "[uvc] excluded class 0xEF from GetProductAndVendorID");
                }
            }
            if (shouldPatchBoardId)
                searchAndPatch(data, PAGE_SIZE, path, boardIdsWithUSBBluetooth[0], kBoardIdSize, BaseDeviceInfo::get().boardIdentifier, kBoardIdSize);
            if (shouldPatchAddress)
                searchAndPatchWithMask(data, PAGE_SIZE, path, kSkipAddressCheckOriginal, kSkipAddressCheckMask, kSkipAddressCheckPatched, kSkipAddressCheckMask);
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
            }
            if (shouldPatchWbsSupport && getKernelVersion() >= KernelVersion::Sonoma) {
                if (KernelPatcher::findAndReplaceWithMask(const_cast<void *>(data), PAGE_SIZE, kWbsSupportOriginal14_0, sizeof(kWbsSupportOriginal14_0), kWbsSupportMask14_0, sizeof(kWbsSupportMask14_0), kWbsSupportPatched14_0, sizeof(kWbsSupportPatched14_0), kWbsSupportPatchMask14_0, sizeof(kWbsSupportPatchMask14_0)) && !loggedWbsPatch) {
                    loggedWbsPatch = true;
                    SYSLOG(MODULE_SHORT, "[wbs] enabled WBS (mSBC 16 kHz) for third-party controllers");
                }
            }
            if (shouldPatchScoClamp && getKernelVersion() >= KernelVersion::Sonoma) {
                if (KernelPatcher::findAndReplace(const_cast<void *>(data), PAGE_SIZE, kScoUnderflowClampOriginal14_0, sizeof(kScoUnderflowClampOriginal14_0), kScoUnderflowClampPatched14_0, sizeof(kScoUnderflowClampPatched14_0)) && !loggedScoClampPatch) {
                    loggedScoClampPatch = true;
                    SYSLOG(MODULE_SHORT, "[sco] clamped HFPSendThread fAudioBytesOutstanding (+0x102) underflow");
                }
                if (KernelPatcher::findAndReplaceWithMask(const_cast<void *>(data), PAGE_SIZE, kScoUnderflowClampDrainOriginal14_0, sizeof(kScoUnderflowClampDrainOriginal14_0), kScoUnderflowClampDrainMask14_0, sizeof(kScoUnderflowClampDrainMask14_0), kScoUnderflowClampDrainPatched14_0, sizeof(kScoUnderflowClampDrainPatched14_0), kScoUnderflowClampDrainPatchMask14_0, sizeof(kScoUnderflowClampDrainPatchMask14_0)) && !loggedScoClampDrainPatch) {
                    loggedScoClampDrainPatch = true;
                    SYSLOG(MODULE_SHORT, "[sco] clamped drain-voice fAudioBytesOutstanding (+0xea) underflow");
                }
            }
            if (shouldPatchNativeDisplay && getKernelVersion() >= KernelVersion::Sonoma) {
                if (KernelPatcher::findAndReplace(const_cast<void *>(data), PAGE_SIZE, kNativeChipsetOriginal, sizeof(kNativeChipsetOriginal), kNativeChipsetPatched, sizeof(kNativeChipsetPatched)) && !loggedNativeChipsetPatch) {
                    loggedNativeChipsetPatch = true;
                    SYSLOG(MODULE_SHORT, "[native] patched controller chipset string -> BCM_4364B3");
                }
                if (KernelPatcher::findAndReplace(const_cast<void *>(data), PAGE_SIZE, kNativeTransportOriginal14_0, sizeof(kNativeTransportOriginal14_0), kNativeTransportPatched14_0, sizeof(kNativeTransportPatched14_0)) && !loggedNativeTransportPatch) {
                    loggedNativeTransportPatch = true;
                    SYSLOG(MODULE_SHORT, "[native] patched controller transport LUT -> PCIe");
                }
            }
        }
    }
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
        shouldPatchNvramCheck = !checkKernelArgument("-btlfxnonvramcheck");
        shouldPatchExcludeUvcClass = getKernelVersion() >= KernelVersion::Sonoma && !checkKernelArgument("-btlfxallowmisc");
        shouldPatchA2DPCheck = checkKernelArgument("-btlfxa2dpcheck");
        if (shouldPatchA2DPCheck)
            SYSLOG(MODULE_SHORT, "[a2dpcheck] bluetoothd Read Clock workaround enabled (fast-connect A2DP bypass)");
        // Realtek 0bda:b00c lacks USB ISOC Alt 6 (63B) and _BCM_WriteWBSEnable;
        // forced mSBC yields len=96 packets that BTAudio decodes to 0 bytes.
        // Default to standard HCI CVSD (8 kHz); allow opt-in via -btlfxwbs.
        shouldPatchWbsSupport = getKernelVersion() >= KernelVersion::Sonoma && checkKernelArgument("-btlfxwbs");
        shouldPatchScoClamp = getKernelVersion() >= KernelVersion::Sonoma && !checkKernelArgument("-btlfxnosco");
        shouldPatchNativeDisplay = getKernelVersion() >= KernelVersion::Sonoma && !checkKernelArgument("-btlfxnonative");
        SYSLOG(MODULE_SHORT, "nvram=%d uvc_excl=%d wbs=%d sco_clamp=%d native=%d", shouldPatchNvramCheck, shouldPatchExcludeUvcClass, shouldPatchWbsSupport, shouldPatchScoClamp, shouldPatchNativeDisplay);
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
