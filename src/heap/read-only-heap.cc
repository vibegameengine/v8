// Copyright 2019 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "src/heap/read-only-heap.h"

#include <cstddef>
#include <cstring>

#include "src/common/globals.h"
#include "src/common/ptr-compr-inl.h"
#include "src/base/platform/platform.h"
#include "src/base/virtual-address-space.h"
#include "src/heap/base-page.h"
#include "src/heap/heap-write-barrier-inl.h"
#include "src/heap/mutable-page.h"
#include "src/heap/read-only-spaces.h"
#include "src/init/isolate-group.h"
#if V8_ENABLE_WEBASSEMBLY
#include "src/trap-handler/trap-handler.h"
#include "src/wasm/wasm-objects-inl.h"
#endif  // V8_ENABLE_WEBASSEMBLY
#include "src/objects/heap-object-inl.h"
#include "src/objects/objects-inl.h"
#include "src/objects/smi.h"
#include "src/sandbox/js-dispatch-table-inl.h"
#include "src/sandbox/trusted-pointer-table.h"
#include "src/snapshot/read-only-deserializer.h"
#include "src/utils/allocation.h"

namespace v8 {
namespace internal {

ReadOnlyHeap::~ReadOnlyHeap() {
#if V8_ENABLE_WEBASSEMBLY && V8_STATIC_ROOTS_BOOL
  if (wasm_null_ != kNullAddress) {
    trap_handler::UnregisterCoveredMemory(wasm_null_, WasmNull::kSize);
  }
#endif  // V8_ENABLE_WEBASSEMBLY && V8_STATIC_ROOTS_BOOL
}

// static
void ReadOnlyHeap::SetUp(Isolate* isolate,
                         SnapshotData* read_only_snapshot_data,
                         bool can_rehash) {
  DCHECK_NOT_NULL(isolate);
  IsolateGroup* group = isolate->isolate_group();
  group->mutex()->AssertHeld();
  if (read_only_snapshot_data != nullptr) {
    bool read_only_heap_created = false;
    ReadOnlyArtifacts* artifacts = group->read_only_artifacts();
    if (!artifacts) {
      if (TrySetUpImported(isolate, read_only_snapshot_data)) {
        artifacts = group->read_only_artifacts();
        read_only_heap_created = true;
      } else {
        artifacts = group->InitializeReadOnlyArtifacts();
        artifacts->InitializeChecksum(read_only_snapshot_data);
        CreateInitialHeapForBootstrapping(isolate, artifacts);
        artifacts->read_only_heap()->DeserializeIntoIsolate(
            isolate, read_only_snapshot_data, can_rehash);
        artifacts->read_only_heap()->DecommitGuardRegions(isolate);
        artifacts->set_initial_next_unique_sfi_id(isolate->next_unique_sfi_id());
        read_only_heap_created = true;
      }
    } else {
      isolate->SetUpFromReadOnlyArtifacts(artifacts);
#ifdef V8_COMPRESS_POINTERS
      isolate->external_pointer_table().SetUpFromReadOnlyArtifacts(
          isolate->heap()->read_only_external_pointer_space(), artifacts);
#endif  // V8_COMPRESS_POINTERS
#ifdef V8_ENABLE_SANDBOX
      isolate->trusted_pointer_table().SetUpFromReadOnlyArtifacts(
          isolate->heap()->read_only_trusted_pointer_space(), artifacts);
#endif  // V8_ENABLE_SANDBOX
      artifacts->read_only_heap()->InitializeIsolateRoots(isolate);
    }
    artifacts->VerifyChecksum(read_only_snapshot_data, read_only_heap_created);
  } else {
    // This path should only be taken in mksnapshot, should only be run once
    // before tearing down the Isolate that holds this ReadOnlyArtifacts and
    // is not thread-safe.
    ReadOnlyArtifacts* artifacts = group->read_only_artifacts();
    CHECK(!artifacts);
    artifacts = group->InitializeReadOnlyArtifacts();
    CreateInitialHeapForBootstrapping(isolate, artifacts);

    // Ensure the first read-only page ends up first in the cage.
    artifacts->read_only_heap()->read_only_space()->EnsurePage();
    artifacts->VerifyChecksum(read_only_snapshot_data, true);
  }
}

void ReadOnlyHeap::DeserializeIntoIsolate(Isolate* isolate,
                                          SnapshotData* read_only_snapshot_data,
                                          bool can_rehash) {
  DCHECK_NOT_NULL(read_only_snapshot_data);

  ReadOnlyDeserializer des(isolate, read_only_snapshot_data, can_rehash);
  des.DeserializeIntoIsolate();
  OnCreateRootsComplete(isolate);

  if (V8_UNLIKELY(v8_flags.extensible_ro_snapshot &&
                  isolate->serializer_enabled())) {
    // If this isolate will be serialized, leave RO space unfinalized and
    // allocatable s.t. it can be extended (e.g. by future Context::New calls).
    // We reach this scenario when creating custom snapshots - these initially
    // create the isolate from the default V8 snapshot, create new customized
    // contexts, and finally reserialize.
  } else {
    InitFromIsolate(isolate);
  }
}

void ReadOnlyHeap::DecommitGuardRegions(Isolate* isolate) {
#ifdef V8_ENABLE_WEBASSEMBLY
#if V8_STATIC_ROOTS_BOOL
  // Protect wasm null.
  if (!isolate->page_allocator()->DecommitPages(
          reinterpret_cast<void*>(isolate->factory()->wasm_null()->address()),
          WasmNull::kSize)) {
    V8::FatalProcessOutOfMemory(isolate, "decommitting WasmNull payload");
  }
#endif  // V8_STATIC_ROOTS_BOOL
#endif  // V8_ENABLE_WEBASSEMBLY

  if (v8_flags.unmap_holes) {
// Protect the payload of each hole.
#define UNMAP_HOLE(CamelName, snake_name, _)                            \
  if (!isolate->page_allocator()->DecommitPages(                        \
          reinterpret_cast<void*>(                                      \
              &isolate->factory()->snake_name()->payload_),             \
          Hole::kPayloadSize)) {                                        \
    V8::FatalProcessOutOfMemory(isolate,                                \
                                "decommitting " #CamelName " payload"); \
  }

    HOLE_LIST(UNMAP_HOLE)
#undef UNMAP_HOLE
  }
}

void ReadOnlyHeap::OnCreateRootsComplete(Isolate* isolate) {
  DCHECK_NOT_NULL(isolate);
  DCHECK(!roots_init_complete_);
  InitializeFromIsolateRoots(isolate);
  roots_init_complete_ = true;
}

void ReadOnlyHeap::OnCreateHeapObjectsComplete(Isolate* isolate) {
  DCHECK_NOT_NULL(isolate);

  // InitFromIsolate mutates MemoryChunk flags which would race with any
  // concurrently-running sweeper tasks. Ensure that sweeping has been
  // completed, i.e. no sweeper tasks are currently running.
  isolate->heap()->EnsureSweepingCompleted(
      Heap::SweepingForcedFinalizationMode::kV8Only,
      CompleteSweepingReason::kReadOnly);

  // Fix the free space maps, for free spaces that were created before the map
  // existed.
  read_only_space()->RepairFreeSpacesBeforeSerialization();

  InitFromIsolate(isolate);

#ifdef VERIFY_HEAP
  if (v8_flags.verify_heap) {
    HeapVerifier::VerifyReadOnlyHeap(isolate->heap());
    HeapVerifier::VerifyHeap(isolate->heap());
  }
#endif
}

// static
void ReadOnlyHeap::CreateInitialHeapForBootstrapping(
    Isolate* isolate, ReadOnlyArtifacts* artifacts) {
  ReadOnlySpace* ro_space = new ReadOnlySpace(isolate->heap());
  std::unique_ptr<ReadOnlyHeap> shared_ro_heap(new ReadOnlyHeap(ro_space));
  isolate->isolate_group()->set_shared_read_only_heap(shared_ro_heap.get());
  artifacts->set_read_only_heap(std::move(shared_ro_heap));
  isolate->SetUpFromReadOnlyArtifacts(artifacts);
}

void ReadOnlyHeap::InitializeIsolateRoots(Isolate* isolate) {
  void* const isolate_ro_roots =
      isolate->roots_table().read_only_roots_begin().location();
  std::memcpy(isolate_ro_roots, read_only_roots_,
              kEntriesCount * sizeof(Address));
}

void ReadOnlyHeap::InitializeFromIsolateRoots(Isolate* isolate) {
  void* const isolate_ro_roots =
      isolate->roots_table().read_only_roots_begin().location();
  std::memcpy(read_only_roots_, isolate_ro_roots,
              kEntriesCount * sizeof(Address));
}

void ReadOnlyHeap::InitFromIsolate(Isolate* isolate) {
  DCHECK(roots_init_complete_);
  read_only_space_->ShrinkPages();

#if V8_ENABLE_WEBASSEMBLY && V8_STATIC_ROOTS_BOOL
  if (trap_handler::IsTrapHandlerEnabled()) {
    CHECK_EQ(wasm_null_, kNullAddress);
    wasm_null_ = isolate->factory()->wasm_null()->address();
    CHECK(trap_handler::RegisterCoveredMemory(wasm_null_, WasmNull::kSize));
  }
#endif  // V8_ENABLE_WEBASSEMBLY && V8_STATIC_ROOTS_BOOL

  ReadOnlyArtifacts* artifacts =
      isolate->isolate_group()->read_only_artifacts();
  read_only_space()->DetachPagesAndAddToArtifacts(artifacts);
  artifacts->ReinstallReadOnlySpace(isolate);

  read_only_space_ = artifacts->shared_read_only_space();

#ifdef DEBUG
  artifacts->VerifyHeapAndSpaceRelationships(isolate);
#endif
}

ReadOnlyHeap::ReadOnlyHeap(ReadOnlySpace* ro_space)
    : read_only_space_(ro_space) {

}

// static
void ReadOnlyHeap::PopulateReadOnlySpaceStatistics(
    SharedMemoryStatistics* statistics) {
  statistics->read_only_space_size_ = 0;
  statistics->read_only_space_used_size_ = 0;
  statistics->read_only_space_physical_size_ = 0;
  ReadOnlyArtifacts* artifacts = IsolateGroup::current()->read_only_artifacts();
  if (artifacts) {
    SharedReadOnlySpace* ro_space = artifacts->shared_read_only_space();
    statistics->read_only_space_size_ = ro_space->CommittedMemory();
    statistics->read_only_space_used_size_ = ro_space->Size();
    statistics->read_only_space_physical_size_ =
        ro_space->CommittedPhysicalMemory();
  }
}

namespace {

constexpr uint64_t kSharedRoMagic = 0x564745524F534831ULL;
constexpr uint32_t kSharedRoVersion = 1;

struct SharedRoHeader {
  uint64_t magic;
  uint32_t version;
  uint32_t ro_mapped_bytes;
  uint64_t default_embedded_blob_code;
  uint32_t default_embedded_blob_code_size;
  uint32_t initial_next_unique_sfi_id;
  uint64_t ro_capacity;
  uint64_t ro_size;
  uint32_t num_segments;
  uint32_t num_pages;
  uint32_t num_ext_ptrs;
  uint32_t num_trusted_ptrs;
  uint32_t num_roots;
  uint32_t snapshot_blob_size;
};

struct SharedRoSegmentDesc {
  uint32_t cage_offset;
  uint32_t size;
};

struct SharedRoPageDesc {
  uint32_t chunk_offset;
  uint32_t chunk_size;
  uint32_t area_start_offset;
  uint32_t area_end_offset;
  uint32_t allocated_bytes;
};

struct SharedRoExtPtrDesc {
  uint32_t handle;
  uint32_t tag;
  uint64_t value;
};

struct SharedRoTrustedPtrDesc {
  uint32_t handle;
  uint32_t cage_offset;
  uint32_t tag;
};

struct ImportedSharedRoState {
  void* section_handle = nullptr;
  const uint8_t* meta_view = nullptr;
  const SharedRoHeader* header = nullptr;
  const SharedRoSegmentDesc* segments = nullptr;
  const SharedRoPageDesc* pages = nullptr;
  const SharedRoExtPtrDesc* ext_ptrs = nullptr;
  const SharedRoTrustedPtrDesc* trusted_ptrs = nullptr;
  const uint32_t* root_offsets = nullptr;
  const char* snapshot_blob = nullptr;
  bool cage_mapped = false;
};

ImportedSharedRoState g_imported_ro;

}

void* ReadOnlyHeap::ExportSharedSection(Isolate* isolate,
                                        const void* snapshot_data,
                                        size_t snapshot_size) {
#if CONTIGUOUS_COMPRESSED_READ_ONLY_SPACE_BOOL && defined(V8_OS_WIN) && \
    defined(V8_ENABLE_SANDBOX)
  if (!isolate) return nullptr;
  IsolateGroup* group = isolate->isolate_group();
  ReadOnlyArtifacts* artifacts = group ? group->read_only_artifacts() : nullptr;
  if (!artifacts || artifacts->pages().empty()) return nullptr;

  const Address cage_base = isolate->cage_base();
  const size_t alloc_granularity =
      GetPlatformVirtualAddressSpace()
          ? GetPlatformVirtualAddressSpace()->allocation_granularity()
          : (64 * KB);
  const size_t commit_page_size = GetPlatformVirtualAddressSpace()->page_size();

  size_t max_ro_end = 0;
  for (ReadOnlyPage* p : artifacts->pages()) {
    size_t end_off = (p->ChunkAddress() - cage_base) + p->size();
    if (end_off > max_ro_end) max_ro_end = end_off;
  }
  const size_t ro_mapped_bytes = RoundUp(max_ro_end, alloc_granularity);
  if (ro_mapped_bytes == 0 ||
      ro_mapped_bytes > kContiguousReadOnlyReservationSize) {
    return nullptr;
  }

  std::vector<SharedRoSegmentDesc> segments;
  for (size_t gran_off = 0; gran_off < ro_mapped_bytes;
       gran_off += alloc_granularity) {
    bool any_committed = false;
    for (size_t sub = 0; sub < alloc_granularity; sub += commit_page_size) {
      if (base::OS::IsMemoryCommitted(cage_base + gran_off + sub,
                                      commit_page_size)) {
        any_committed = true;
        break;
      }
    }
    if (any_committed) {
      if (!segments.empty() &&
          segments.back().cage_offset + segments.back().size == gran_off) {
        segments.back().size += static_cast<uint32_t>(alloc_granularity);
      } else {
        segments.push_back(
            {static_cast<uint32_t>(gran_off),
             static_cast<uint32_t>(alloc_granularity)});
      }
    }
  }
  if (segments.empty()) return nullptr;

  const auto& pages = artifacts->pages();
  const auto& ext_reg = artifacts->external_pointer_registry();
  const auto& trusted_reg = artifacts->trusted_pointer_registry();
  for (const auto& entry : trusted_reg) {
    if (entry.value < cage_base || entry.value >= cage_base + ro_mapped_bytes) {
      return nullptr;
    }
  }
  ReadOnlyHeap* ro_heap = artifacts->read_only_heap();

  size_t meta_bytes = sizeof(SharedRoHeader) +
                      segments.size() * sizeof(SharedRoSegmentDesc) +
                      pages.size() * sizeof(SharedRoPageDesc) +
                      ext_reg.size() * sizeof(SharedRoExtPtrDesc) +
                      trusted_reg.size() * sizeof(SharedRoTrustedPtrDesc) +
                      kEntriesCount * sizeof(uint32_t) + snapshot_size;
  size_t total_section_bytes =
      ro_mapped_bytes + RoundUp(meta_bytes, alloc_granularity);

  void* writable_view = nullptr;
  void* rw_handle = nullptr;
  if (!base::OS::CreateWritableSharedSection(total_section_bytes,
                                             &writable_view, &rw_handle)) {
    return nullptr;
  }

  uint8_t* dst = static_cast<uint8_t*>(writable_view);
  for (size_t off = 0; off < max_ro_end; off += commit_page_size) {
    if (base::OS::IsMemoryCommitted(cage_base + off, commit_page_size)) {
      std::memcpy(dst + off, reinterpret_cast<const void*>(cage_base + off),
                  commit_page_size);
    }
  }

  uint8_t* cursor = dst + ro_mapped_bytes;
  auto* hdr = reinterpret_cast<SharedRoHeader*>(cursor);
  hdr->magic = kSharedRoMagic;
  hdr->version = kSharedRoVersion;
  hdr->ro_mapped_bytes = static_cast<uint32_t>(ro_mapped_bytes);
  hdr->default_embedded_blob_code =
      reinterpret_cast<uint64_t>(&ReadOnlyHeap::SetUp);
  hdr->default_embedded_blob_code_size = Isolate::CurrentEmbeddedBlobCodeSize();
  hdr->initial_next_unique_sfi_id =
      static_cast<uint32_t>(artifacts->initial_next_unique_sfi_id());
  hdr->ro_capacity = artifacts->accounting_stats().Capacity();
  hdr->ro_size = artifacts->accounting_stats().Size();
  hdr->num_segments = static_cast<uint32_t>(segments.size());
  hdr->num_pages = static_cast<uint32_t>(pages.size());
  hdr->num_ext_ptrs = static_cast<uint32_t>(ext_reg.size());
  hdr->num_trusted_ptrs = static_cast<uint32_t>(trusted_reg.size());
  hdr->num_roots = static_cast<uint32_t>(kEntriesCount);
  hdr->snapshot_blob_size =
      snapshot_data ? static_cast<uint32_t>(snapshot_size) : 0;
  cursor += sizeof(SharedRoHeader);

  std::memcpy(cursor, segments.data(),
              segments.size() * sizeof(SharedRoSegmentDesc));
  cursor += segments.size() * sizeof(SharedRoSegmentDesc);

  auto* out_pages = reinterpret_cast<SharedRoPageDesc*>(cursor);
  for (size_t i = 0; i < pages.size(); ++i) {
    ReadOnlyPage* p = pages[i];
    out_pages[i].chunk_offset =
        static_cast<uint32_t>(p->ChunkAddress() - cage_base);
    out_pages[i].chunk_size = static_cast<uint32_t>(p->size());
    out_pages[i].area_start_offset =
        static_cast<uint32_t>(p->area_start() - cage_base);
    out_pages[i].area_end_offset =
        static_cast<uint32_t>(p->area_end() - cage_base);
    out_pages[i].allocated_bytes = static_cast<uint32_t>(p->allocated_bytes());
  }
  cursor += pages.size() * sizeof(SharedRoPageDesc);

  auto* out_ext = reinterpret_cast<SharedRoExtPtrDesc*>(cursor);
  for (size_t i = 0; i < ext_reg.size(); ++i) {
    out_ext[i].handle = ext_reg[i].handle;
    out_ext[i].tag = static_cast<uint32_t>(ext_reg[i].tag);
    out_ext[i].value = static_cast<uint64_t>(ext_reg[i].value);
  }
  cursor += ext_reg.size() * sizeof(SharedRoExtPtrDesc);

  auto* out_trusted = reinterpret_cast<SharedRoTrustedPtrDesc*>(cursor);
  for (size_t i = 0; i < trusted_reg.size(); ++i) {
    out_trusted[i].handle = trusted_reg[i].handle;
    out_trusted[i].cage_offset =
        static_cast<uint32_t>(trusted_reg[i].value - cage_base);
    out_trusted[i].tag = static_cast<uint32_t>(trusted_reg[i].tag);
  }
  cursor += trusted_reg.size() * sizeof(SharedRoTrustedPtrDesc);

  auto* out_roots = reinterpret_cast<uint32_t*>(cursor);
  for (size_t i = 0; i < kEntriesCount; ++i) {
    Address root = ro_heap->read_only_roots_[i];
    out_roots[i] = (root == kNullAddress)
                       ? 0xFFFFFFFFu
                       : static_cast<uint32_t>(root - cage_base);
  }
  cursor += kEntriesCount * sizeof(uint32_t);

  if (snapshot_data && snapshot_size > 0) {
    std::memcpy(cursor, snapshot_data, snapshot_size);
  }

  return base::OS::FinalizeReadOnlySharedSection(writable_view, rw_handle);
#else
  USE(isolate);
  USE(snapshot_data);
  USE(snapshot_size);
  return nullptr;
#endif
}

bool ReadOnlyHeap::ImportSharedSection(void* section_handle,
                                       const char** out_snapshot_data,
                                       int* out_snapshot_size) {
#if CONTIGUOUS_COMPRESSED_READ_ONLY_SPACE_BOOL && defined(V8_OS_WIN) && \
    defined(V8_ENABLE_SANDBOX)
  if (!section_handle) return false;
  if (g_imported_ro.header) {
    if (out_snapshot_data) *out_snapshot_data = g_imported_ro.snapshot_blob;
    if (out_snapshot_size) {
      *out_snapshot_size =
          static_cast<int>(g_imported_ro.header->snapshot_blob_size);
    }
    return true;
  }
  size_t view_size = 0;
  const uint8_t* full_view = static_cast<const uint8_t*>(
      base::OS::MapReadOnlySharedSection(section_handle, 0, 0, &view_size));
  if (!full_view || view_size < sizeof(SharedRoHeader)) {
    base::OS::UnmapReadOnlySharedSection(full_view);
    return false;
  }

  const size_t alloc_granularity =
      GetPlatformVirtualAddressSpace()
          ? GetPlatformVirtualAddressSpace()->allocation_granularity()
          : (64 * KB);
  const SharedRoHeader* found = nullptr;
  const size_t max_probe =
      std::min(kContiguousReadOnlyReservationSize, view_size);
  for (size_t probe = alloc_granularity;
       probe + sizeof(SharedRoHeader) <= max_probe;
       probe += alloc_granularity) {
    const auto* cand = reinterpret_cast<const SharedRoHeader*>(full_view + probe);
    if (cand->magic == kSharedRoMagic && cand->version == kSharedRoVersion &&
        cand->ro_mapped_bytes == probe) {
      found = cand;
      break;
    }
  }
  if (!found || found->default_embedded_blob_code !=
                    reinterpret_cast<uint64_t>(&ReadOnlyHeap::SetUp) ||
      found->num_roots != kEntriesCount || found->num_segments == 0 ||
      found->num_pages == 0) {
    base::OS::UnmapReadOnlySharedSection(full_view);
    return false;
  }

  const size_t hdr_offset =
      static_cast<size_t>(reinterpret_cast<const uint8_t*>(found) - full_view);
  const uint64_t needed =
      static_cast<uint64_t>(hdr_offset) + sizeof(SharedRoHeader) +
      static_cast<uint64_t>(found->num_segments) * sizeof(SharedRoSegmentDesc) +
      static_cast<uint64_t>(found->num_pages) * sizeof(SharedRoPageDesc) +
      static_cast<uint64_t>(found->num_ext_ptrs) * sizeof(SharedRoExtPtrDesc) +
      static_cast<uint64_t>(found->num_trusted_ptrs) *
          sizeof(SharedRoTrustedPtrDesc) +
      static_cast<uint64_t>(found->num_roots) * sizeof(uint32_t) +
      static_cast<uint64_t>(found->snapshot_blob_size);
  if (needed > view_size) {
    base::OS::UnmapReadOnlySharedSection(full_view);
    return false;
  }

  const uint8_t* cursor =
      reinterpret_cast<const uint8_t*>(found) + sizeof(SharedRoHeader);
  g_imported_ro.section_handle = section_handle;
  g_imported_ro.meta_view = full_view;
  g_imported_ro.header = found;
  g_imported_ro.segments = reinterpret_cast<const SharedRoSegmentDesc*>(cursor);
  cursor += found->num_segments * sizeof(SharedRoSegmentDesc);
  g_imported_ro.pages = reinterpret_cast<const SharedRoPageDesc*>(cursor);
  cursor += found->num_pages * sizeof(SharedRoPageDesc);
  g_imported_ro.ext_ptrs = reinterpret_cast<const SharedRoExtPtrDesc*>(cursor);
  cursor += found->num_ext_ptrs * sizeof(SharedRoExtPtrDesc);
  g_imported_ro.trusted_ptrs =
      reinterpret_cast<const SharedRoTrustedPtrDesc*>(cursor);
  cursor += found->num_trusted_ptrs * sizeof(SharedRoTrustedPtrDesc);
  g_imported_ro.root_offsets = reinterpret_cast<const uint32_t*>(cursor);
  cursor += found->num_roots * sizeof(uint32_t);
  g_imported_ro.snapshot_blob =
      found->snapshot_blob_size > 0 ? reinterpret_cast<const char*>(cursor)
                                    : nullptr;
  if (out_snapshot_data) *out_snapshot_data = g_imported_ro.snapshot_blob;
  if (out_snapshot_size) {
    *out_snapshot_size = static_cast<int>(found->snapshot_blob_size);
  }
  return true;
#else
  USE(section_handle);
  USE(out_snapshot_data);
  USE(out_snapshot_size);
  return false;
#endif
}

bool ReadOnlyHeap::HasImportedSharedSection() {
  return g_imported_ro.header != nullptr;
}

bool ReadOnlyHeap::MapImportedCagePrefix(VirtualAddressSpace* sandbox_vas,
                                         Address cage_base,
                                         size_t ro_reservation_size) {
#if CONTIGUOUS_COMPRESSED_READ_ONLY_SPACE_BOOL && defined(V8_OS_WIN) && \
    defined(V8_ENABLE_SANDBOX)
  if (!g_imported_ro.header || !sandbox_vas) return false;
  const SharedRoHeader* hdr = g_imported_ro.header;
  if (hdr->ro_mapped_bytes > ro_reservation_size) return false;
  base::OS::EnsureWin32MemoryAPILoaded();
  auto shm_handle =
      v8::SharedMemoryHandle::FromPlatformHandle(g_imported_ro.section_handle);

  uint32_t prev_end = 0;
  uint32_t mapped_segs = 0;
  bool ok = true;
  for (uint32_t i = 0; i < hdr->num_segments; ++i) {
    const auto& seg = g_imported_ro.segments[i];
    if (seg.cage_offset > prev_end) {
      if (!sandbox_vas->AllocateGuardRegion(cage_base + prev_end,
                                            seg.cage_offset - prev_end)) {
        ok = false;
        break;
      }
    }
    Address got = sandbox_vas->AllocateSharedPages(
        cage_base + seg.cage_offset, seg.size, PagePermissions::kRead,
        shm_handle, seg.cage_offset);
    if (got != cage_base + seg.cage_offset) {
      if (got != kNullAddress) {
        sandbox_vas->FreeSharedPages(got, seg.size);
      }
      if (seg.cage_offset > prev_end) {
        sandbox_vas->FreeGuardRegion(cage_base + prev_end,
                                     seg.cage_offset - prev_end);
      }
      ok = false;
      break;
    }
    prev_end = seg.cage_offset + seg.size;
    mapped_segs = i + 1;
  }
  if (ok && prev_end < ro_reservation_size) {
    if (!sandbox_vas->AllocateGuardRegion(cage_base + prev_end,
                                          ro_reservation_size - prev_end)) {
      ok = false;
    }
  }
  if (!ok) {
    uint32_t undo_end = 0;
    for (uint32_t i = 0; i < mapped_segs; ++i) {
      const auto& seg = g_imported_ro.segments[i];
      if (seg.cage_offset > undo_end) {
        sandbox_vas->FreeGuardRegion(cage_base + undo_end,
                                     seg.cage_offset - undo_end);
      }
      sandbox_vas->FreeSharedPages(cage_base + seg.cage_offset, seg.size);
      undo_end = seg.cage_offset + seg.size;
    }
    return false;
  }
  g_imported_ro.cage_mapped = true;
  return true;
#else
  USE(sandbox_vas);
  USE(cage_base);
  USE(ro_reservation_size);
  return false;
#endif
}

void ReadOnlyHeap::UnmapImportedCagePrefix(VirtualAddressSpace* sandbox_vas,
                                           Address cage_base,
                                           size_t ro_reservation_size) {
#if CONTIGUOUS_COMPRESSED_READ_ONLY_SPACE_BOOL && defined(V8_OS_WIN) && \
    defined(V8_ENABLE_SANDBOX)
  if (!g_imported_ro.header || !g_imported_ro.cage_mapped || !sandbox_vas) {
    return;
  }
  const SharedRoHeader* hdr = g_imported_ro.header;
  uint32_t prev_end = 0;
  for (uint32_t i = 0; i < hdr->num_segments; ++i) {
    const auto& seg = g_imported_ro.segments[i];
    if (seg.cage_offset > prev_end) {
      sandbox_vas->FreeGuardRegion(cage_base + prev_end,
                                   seg.cage_offset - prev_end);
    }
    sandbox_vas->FreeSharedPages(cage_base + seg.cage_offset, seg.size);
    prev_end = seg.cage_offset + seg.size;
  }
  if (prev_end < ro_reservation_size) {
    sandbox_vas->FreeGuardRegion(cage_base + prev_end,
                                 ro_reservation_size - prev_end);
  }
  g_imported_ro.cage_mapped = false;
#else
  USE(sandbox_vas);
  USE(cage_base);
  USE(ro_reservation_size);
#endif
}

bool ReadOnlyHeap::TrySetUpImported(Isolate* isolate,
                                    SnapshotData* read_only_snapshot_data) {
#if CONTIGUOUS_COMPRESSED_READ_ONLY_SPACE_BOOL && defined(V8_OS_WIN) && \
    defined(V8_ENABLE_SANDBOX)
  if (!g_imported_ro.header || !g_imported_ro.cage_mapped || !isolate) {
    return false;
  }
  const SharedRoHeader* hdr = g_imported_ro.header;
  const Address cage_base = isolate->cage_base();
  IsolateGroup* group = isolate->isolate_group();

  ReadOnlyArtifacts* artifacts = group->InitializeReadOnlyArtifacts();
  artifacts->set_imported_shared_mapping(true);
  artifacts->InitializeChecksum(read_only_snapshot_data);
  artifacts->set_initial_next_unique_sfi_id(hdr->initial_next_unique_sfi_id);

  ReadOnlySpace* ro_space = new ReadOnlySpace(isolate->heap());
  std::unique_ptr<ReadOnlyHeap> shared_ro_heap(new ReadOnlyHeap(ro_space));
  group->set_shared_read_only_heap(shared_ro_heap.get());
  artifacts->set_read_only_heap(std::move(shared_ro_heap));

  std::vector<ReadOnlyPage*> pages;
  pages.reserve(hdr->num_pages);
  AllocationStats stats;
  for (uint32_t i = 0; i < hdr->num_pages; ++i) {
    const auto& pd = g_imported_ro.pages[i];
    Address area_start = cage_base + pd.area_start_offset;
    Address area_end = cage_base + pd.area_end_offset;
    auto* page = new ReadOnlyPage(isolate->heap(), ro_space, pd.chunk_size,
                                  area_start, area_end, VirtualMemory());
    MemoryChunk::RegisterMetadataPointer(page, isolate);
    page->MakeHeaderRelocatableAndMarkAsSealed();
    stats.IncreaseCapacity(area_end - area_start);
    stats.IncreaseAllocatedBytes(pd.allocated_bytes, page);
    pages.push_back(page);
  }

  delete ro_space;
  artifacts->Initialize(isolate, std::move(pages), stats);
  artifacts->read_only_heap()->read_only_space_ =
      artifacts->shared_read_only_space();

  std::vector<ReadOnlyArtifacts::ExternalPointerRegistryEntry> ext_entries;
  ext_entries.reserve(hdr->num_ext_ptrs);
  for (uint32_t i = 0; i < hdr->num_ext_ptrs; ++i) {
    const auto& ed = g_imported_ro.ext_ptrs[i];
    ext_entries.emplace_back(ed.handle, static_cast<Address>(ed.value),
                             static_cast<ExternalPointerTag>(ed.tag));
  }
  artifacts->set_external_pointer_registry(std::move(ext_entries));

  std::vector<ReadOnlyArtifacts::TrustedPointerRegistryEntry> trusted_entries;
  trusted_entries.reserve(hdr->num_trusted_ptrs);
  for (uint32_t i = 0; i < hdr->num_trusted_ptrs; ++i) {
    const auto& td = g_imported_ro.trusted_ptrs[i];
    if (td.cage_offset >= hdr->ro_mapped_bytes) {
      return false;
    }
    trusted_entries.emplace_back(
        td.handle, cage_base + td.cage_offset,
        static_cast<IndirectPointerTag>(td.tag));
  }
  artifacts->set_trusted_pointer_registry(std::move(trusted_entries));

  ReadOnlyHeap* ro_heap = artifacts->read_only_heap();
  for (size_t i = 0; i < kEntriesCount; ++i) {
    uint32_t off = g_imported_ro.root_offsets[i];
    ro_heap->read_only_roots_[i] =
        (off == 0xFFFFFFFFu) ? kNullAddress : (cage_base + off);
  }
  ro_heap->roots_init_complete_ = true;

  isolate->SetUpFromReadOnlyArtifacts(artifacts);
  isolate->external_pointer_table().SetUpFromReadOnlyArtifacts(
      isolate->heap()->read_only_external_pointer_space(), artifacts);
  isolate->trusted_pointer_table().SetUpFromReadOnlyArtifacts(
      isolate->heap()->read_only_trusted_pointer_space(), artifacts);
  ro_heap->InitializeIsolateRoots(isolate);

#if V8_ENABLE_WEBASSEMBLY && V8_STATIC_ROOTS_BOOL
  if (trap_handler::IsTrapHandlerEnabled()) {
    ro_heap->wasm_null_ = isolate->factory()->wasm_null()->address();
    CHECK(trap_handler::RegisterCoveredMemory(ro_heap->wasm_null_,
                                              WasmNull::kSize));
  }
#endif

#ifdef DEBUG
  artifacts->VerifyHeapAndSpaceRelationships(isolate);
#endif
  return true;
#else
  USE(isolate);
  USE(read_only_snapshot_data);
  return false;
#endif
}

bool ReadOnlyHeap::IsCurrentGroupMappedShared(const Isolate* isolate,
                                              size_t* out_mapped_bytes) {
  if (out_mapped_bytes) {
    *out_mapped_bytes =
        g_imported_ro.header ? g_imported_ro.header->ro_mapped_bytes : 0;
  }
  if (!isolate) return false;
  ReadOnlyArtifacts* artifacts =
      isolate->isolate_group() ? isolate->isolate_group()->read_only_artifacts()
                               : nullptr;
  return artifacts && artifacts->imported_shared_mapping();
}

// static
bool ReadOnlyHeap::Contains(Address address) {
  return MemoryChunk::FromAddress(address)->InReadOnlySpace();
}

// static
bool ReadOnlyHeap::Contains(Tagged<HeapObject> object) {
  return Contains(object.address());
}

// static
bool ReadOnlyHeap::SandboxSafeContains(Tagged<HeapObject> object) {
#ifdef V8_ENABLE_SANDBOX
  return MemoryChunk::FromHeapObject(object)->SandboxSafeInReadOnlySpace();
#else
  return Contains(object);
#endif
}

ReadOnlyHeapObjectIterator::ReadOnlyHeapObjectIterator(
    const ReadOnlyHeap* ro_heap)
    : ReadOnlyHeapObjectIterator(ro_heap->read_only_space()) {}

ReadOnlyHeapObjectIterator::ReadOnlyHeapObjectIterator(
    const ReadOnlySpace* ro_space)
    : ro_space_(ro_space),
      current_page_(ro_space->pages().begin()),
      page_iterator_(
          current_page_ == ro_space->pages().end() ? nullptr : *current_page_) {
}

Tagged<HeapObject> ReadOnlyHeapObjectIterator::Next() {
  while (current_page_ != ro_space_->pages().end()) {
    Tagged<HeapObject> obj = page_iterator_.Next();
    if (!obj.is_null()) return obj;

    ++current_page_;
    if (current_page_ == ro_space_->pages().end()) return Tagged<HeapObject>();
    page_iterator_.Reset(*current_page_);
  }

  DCHECK_EQ(current_page_, ro_space_->pages().end());
  return Tagged<HeapObject>();
}

ReadOnlyPageObjectIterator::ReadOnlyPageObjectIterator(
    const ReadOnlyPage* page, SkipFreeSpaceOrFiller skip_free_space_or_filler)
    : ReadOnlyPageObjectIterator(
          page, page == nullptr ? kNullAddress : page->GetAreaStart(),
          skip_free_space_or_filler) {}

ReadOnlyPageObjectIterator::ReadOnlyPageObjectIterator(
    const ReadOnlyPage* page, Address current_addr,
    SkipFreeSpaceOrFiller skip_free_space_or_filler)
    : page_(page),
      current_addr_(current_addr),
      skip_free_space_or_filler_(skip_free_space_or_filler) {
  DCHECK_GE(current_addr, page->GetAreaStart());
  DCHECK_LT(current_addr, page->GetAreaStart() + page->area_size());
}

Tagged<HeapObject> ReadOnlyPageObjectIterator::Next() {
  if (page_ == nullptr) return {};

  Address end = page_->GetAreaStart() + page_->area_size();
  for (;;) {
    DCHECK_LE(current_addr_, end);
    if (current_addr_ == end) return {};

    Tagged<HeapObject> object = HeapObject::FromAddress(current_addr_);
#if V8_ENABLE_WEBASSEMBLY
    if (IsWasmNull(object)) {
      current_addr_ += ALIGN_TO_ALLOCATION_ALIGNMENT(WasmNull::kSize);
      return object;
    }
#endif  // V8_ENABLE_WEBASSEMBLY
    const uint32_t object_size = object->SafeSize().value();
    current_addr_ += ALIGN_TO_ALLOCATION_ALIGNMENT(object_size);

    if (skip_free_space_or_filler_ == SkipFreeSpaceOrFiller::kYes &&
        IsFreeSpaceOrFiller(object)) {
      continue;
    }

    DCHECK_VALID_REGULAR_OBJECT_SIZE(object_size);
    return object;
  }
}

void ReadOnlyPageObjectIterator::Reset(const ReadOnlyPage* page) {
  page_ = page;
  current_addr_ = page->GetAreaStart();
}

}  // namespace internal
}  // namespace v8
