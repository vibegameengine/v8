#include "src/heap/gray-marking.h"

namespace v8 {
namespace internal {

MarkingBitmap* GrayBitmaps::Ensure(MutablePage* page) {
  auto fresh = std::make_unique<MarkingBitmap>();
  base::MutexGuard guard(&mutex_);
  if (MarkingBitmap* existing = page->gray_bitmap()) return existing;
  MarkingBitmap* bitmap = fresh.get();
  bitmaps_[page] = std::move(fresh);
  page->set_gray_bitmap(bitmap);
  return bitmap;
}

void GrayBitmaps::Forget(MutablePage* page) {
  base::MutexGuard guard(&mutex_);
  page->set_gray_bitmap(nullptr);
  bitmaps_.erase(page);
}

std::atomic<bool> DeferredReblack::active_{false};

namespace {
base::Mutex* DeferredSeedsMutex() {
  static base::Mutex mutex;
  return &mutex;
}
std::vector<Address>* DeferredSeeds() {
  static std::vector<Address> seeds;
  return &seeds;
}
}  // namespace

void DeferredReblack::Add(Address object) {
  base::MutexGuard guard(DeferredSeedsMutex());
  DeferredSeeds()->push_back(object);
}

void DeferredReblack::Take(std::vector<Address>* seeds) {
  base::MutexGuard guard(DeferredSeedsMutex());
  seeds->swap(*DeferredSeeds());
  DeferredSeeds()->clear();
}

void GrayBitmaps::ReleaseAll() {
  base::MutexGuard guard(&mutex_);
  for (auto& [page, bitmap] : bitmaps_) {
    page->set_gray_bitmap(nullptr);
  }
  bitmaps_.clear();
}

}  // namespace internal
}  // namespace v8
