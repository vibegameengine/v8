#ifndef V8_HEAP_GRAY_MARKING_H_
#define V8_HEAP_GRAY_MARKING_H_

#include <atomic>
#include <memory>
#include <unordered_map>
#include <vector>

#include "src/base/platform/mutex.h"
#include "src/heap/heap-layout.h"
#include "src/heap/marking.h"
#include "src/heap/mutable-page.h"
#include "src/objects/heap-object.h"

namespace v8 {
namespace internal {

class GrayBitmaps final {
 public:
  GrayBitmaps() = default;
  GrayBitmaps(const GrayBitmaps&) = delete;
  GrayBitmaps& operator=(const GrayBitmaps&) = delete;

  MarkingBitmap* Ensure(MutablePage* page);
  void Forget(MutablePage* page);
  void ReleaseAll();

  void SetReblackActive(bool active) {
    reblack_active_.store(active, std::memory_order_relaxed);
  }
  V8_INLINE bool IsReblackActive() const {
    return reblack_active_.load(std::memory_order_relaxed);
  }
  void AddReblack(Address object);
  void TakeReblack(std::vector<Address>* seeds);

 private:
  base::Mutex mutex_;
  std::unordered_map<MutablePage*, std::unique_ptr<MarkingBitmap>> bitmaps_;
  std::atomic<bool> reblack_active_{false};
  base::Mutex reblack_mutex_;
  std::vector<Address> reblack_seeds_;
};

struct GrayBits final : public AllStatic {
  static V8_INLINE bool IsGray(const Isolate* isolate,
                               Tagged<HeapObject> object) {
    if (HeapLayout::InReadOnlySpace(object)) return false;
    MarkingBitmap* bitmap =
        MutablePage::FromHeapObject(isolate, object)->gray_bitmap();
    if (!bitmap) return false;
    uintptr_t* cell;
    uintptr_t mask;
    Locate(bitmap, object.ptr(), &cell, &mask);
    return (std::atomic_ref<uintptr_t>(*cell).load(std::memory_order_acquire) &
            mask) != 0;
  }

  static V8_INLINE bool TrySet(const Isolate* isolate, GrayBitmaps* bitmaps,
                               Tagged<HeapObject> object) {
    MutablePage* page = MutablePage::FromHeapObject(isolate, object);
    MarkingBitmap* bitmap = page->gray_bitmap();
    if (!bitmap) bitmap = bitmaps->Ensure(page);
    uintptr_t* cell;
    uintptr_t mask;
    Locate(bitmap, object.ptr(), &cell, &mask);
    return (std::atomic_ref<uintptr_t>(*cell).fetch_or(
                mask, std::memory_order_seq_cst) &
            mask) == 0;
  }

  static V8_INLINE bool TryClear(const Isolate* isolate,
                                 Tagged<HeapObject> object) {
    if (HeapLayout::InReadOnlySpace(object)) return false;
    MarkingBitmap* bitmap =
        MutablePage::FromHeapObject(isolate, object)->gray_bitmap();
    if (!bitmap) return false;
    uintptr_t* cell;
    uintptr_t mask;
    Locate(bitmap, object.ptr(), &cell, &mask);
    std::atomic_ref<uintptr_t> ref(*cell);
    if ((ref.load(std::memory_order_acquire) & mask) == 0) return false;
    return (ref.fetch_and(~mask, std::memory_order_seq_cst) & mask) != 0;
  }

 private:
  static V8_INLINE void Locate(MarkingBitmap* bitmap, Address address,
                               uintptr_t** cell, uintptr_t* mask) {
    const auto index = MarkingBitmap::AddressToIndex(address);
    *cell = bitmap->cells() + MarkingBitmap::IndexToCell(index);
    *mask = MarkingBitmap::IndexInCellMask(index);
  }
};

}  // namespace internal
}  // namespace v8

#endif  // V8_HEAP_GRAY_MARKING_H_
