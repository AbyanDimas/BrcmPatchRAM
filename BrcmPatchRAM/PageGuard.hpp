//
//  PageGuard.hpp
//  BlueToolFixup
//
//  Combined APFS compressed-chunk page guard for macOS 14+ (Sonoma/Sequoia/Tahoe).
//  Mitigates acidanthera/bugtracker#2575 (SIGBUS / decmpfs error 94 on bluetoothd
//  and BlueTool when BlueToolFixup patches UBC pages inside compressed chunks).
//
//  - Chunk size 64 KiB subsumes 16 KiB (Sonoma/Sequoia), 32 KiB, and 64 KiB chunks.
//  - Excludes only the faulting page (start + required), not the entire cluster.
//  - Host-testable with zero kernel dependencies.
//
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096
#endif

namespace PageGuard {

static constexpr uint64_t kPageSize = 4096ULL;
static constexpr uint64_t kChunkSize = 0x10000ULL; // 64 KiB: covers 16/32/64 KiB decmpfs units
static constexpr size_t kMaxTrackedPages = 32;
static constexpr uint64_t kMaxValidOffset = static_cast<uint64_t>(INT64_MAX) - kPageSize;

struct TrackedMeta {
    void *vp;
    uint32_t vid;
    uint64_t offset;
};

struct SelectionTable {
    TrackedMeta entries[kMaxTrackedPages];
    size_t count;
    size_t nextVictim;

    // Select a slot to record (vp, vid, offset). Caller holds lock.
    // Returns true if a brand-new slot was appended (count increased).
    bool selectSlot(void *vp, uint32_t vid, uint64_t offset, size_t *outSlot, bool *outNew) {
        if (vp == nullptr || (offset % kPageSize) != 0 || offset > kMaxValidOffset) {
            return false;
        }
        size_t staleSlot = kMaxTrackedPages;
        for (size_t i = 0; i < count; ++i) {
            if (entries[i].vp == vp) {
                if (entries[i].vid == vid && entries[i].offset == offset) {
                    *outSlot = i;
                    *outNew = false;
                    return true;
                }
                if (entries[i].vid != vid && staleSlot == kMaxTrackedPages) {
                    staleSlot = i;
                }
            }
        }
        if (staleSlot < kMaxTrackedPages) {
            entries[staleSlot].vid = vid;
            entries[staleSlot].offset = offset;
            *outSlot = staleSlot;
            *outNew = false;
            return true;
        }
        if (count < kMaxTrackedPages) {
            const size_t slot = count++;
            entries[slot].vid = vid;
            entries[slot].offset = offset;
            // Caller publishes entries[slot].vp with release ordering after copying payloads.
            *outSlot = slot;
            *outNew = true;
            return true;
        }
        const size_t slot = nextVictim;
        nextVictim = (nextVictim + 1) % kMaxTrackedPages;
        entries[slot].vid = vid;
        entries[slot].offset = offset;
        *outSlot = slot;
        *outNew = false;
        return true;
    }

    // Collect tracked neighbour offsets sharing any kChunkSize window with [start, start + size),
    // excluding only the faulting page (start + required). Caller holds lock.
    size_t selectNeighbours(const void *vp, uint32_t vid, uint64_t start,
                            uint64_t size, uint64_t required, uint64_t *outOffsets,
                            size_t outCap) const {
        if (vp == nullptr || outOffsets == nullptr || outCap == 0 ||
            size == 0 || required >= size || start > UINT64_MAX - (size - 1)) {
            return 0;
        }
        const uint64_t end = start + size - 1;
        const uint64_t firstChunk = start / kChunkSize;
        const uint64_t lastChunk = end / kChunkSize;
        const uint64_t faultPage = (start + required) / kPageSize;

        size_t n = 0;
        for (size_t i = 0; i < count && n < outCap; ++i) {
            const TrackedMeta &e = entries[i];
            if (e.vp != vp || e.vid != vid) {
                continue;
            }
            const uint64_t chunk = e.offset / kChunkSize;
            if (chunk >= firstChunk && chunk <= lastChunk && (e.offset / kPageSize) != faultPage) {
                outOffsets[n++] = e.offset;
            }
        }
        return n;
    }
};

} // namespace PageGuard
