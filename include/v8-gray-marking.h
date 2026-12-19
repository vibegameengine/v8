#ifndef INCLUDE_V8_GRAY_MARKING_H_
#define INCLUDE_V8_GRAY_MARKING_H_

#include <stddef.h>
#include <stdint.h>

#include <vector>

#include "v8-local-handle.h"
#include "v8-persistent-handle.h"
#include "v8-sandbox.h"
#include "v8-traced-handle.h"
#include "v8config.h"

namespace v8 {

class Isolate;
class Value;

struct GrayMarkingEdge {
  uintptr_t from;
  uintptr_t to;
};

struct GrayMarkingEphemeron {
  uintptr_t table;
  uintptr_t key;
  uintptr_t value;
};

struct GrayMarkingWeakRef {
  uintptr_t ref;
  uintptr_t target;
};

struct GrayMarkingHandle {
  uintptr_t global;
  uintptr_t object;
};

class GrayRootMarker {
 public:
  virtual void Mark(const Global<Value>& root) = 0;
  virtual void Mark(const TracedReferenceBase& root) = 0;

 protected:
  ~GrayRootMarker() = default;
};

class GrayWrapperMarker {
 public:
  virtual void Mark(const TracedReferenceBase& reference) = 0;
  virtual void Mark(const Global<Value>& handle) = 0;

 protected:
  ~GrayWrapperMarker() = default;
};

class GrayMarkingResult {
 public:
  virtual uintptr_t AddressOf(const Global<Value>& handle) const = 0;
  virtual uintptr_t AddressOf(const TracedReferenceBase& reference) const = 0;
  virtual bool IsMarked(uintptr_t object) const = 0;
  virtual uintptr_t InnerGlobalOfProxy(uintptr_t object) const = 0;
  virtual void TakeRecords(
      std::vector<std::vector<uintptr_t>>* objects,
      std::vector<std::vector<GrayMarkingEdge>>* edges) const = 0;
  virtual const uintptr_t* EphemeronTables(size_t* count) const = 0;
  virtual const GrayMarkingEphemeron* Ephemerons(size_t* count) const = 0;
  virtual const GrayMarkingWeakRef* WeakRefs(size_t* count) const = 0;
  virtual const GrayMarkingHandle* GrayHandles(size_t* count) const = 0;
  virtual const uintptr_t* ReblackSeeds(size_t* count) const = 0;

 protected:
  ~GrayMarkingResult() = default;
};

class GrayMarkingClient {
 public:
  virtual ~GrayMarkingClient() = default;
  virtual void MarkGrayRoots(GrayRootMarker& marker) = 0;
  virtual void GrayMarkingFinished(const GrayMarkingResult& result) = 0;
  virtual bool TracesWrappers() const { return false; }
  virtual uint16_t GrayHandleClassId() const { return 0; }
  virtual CppHeapPointerTag WrapperTag() const {
    return CppHeapPointerTag::kFirstEmbedderWrappableTag;
  }
  virtual void TraceWrapper(void* wrappable, GrayWrapperMarker& marker) {}
};

V8_EXPORT void SetGrayMarkingClient(Isolate* isolate, GrayMarkingClient* client);
V8_EXPORT bool IsIncrementalMarking(Isolate* isolate);
V8_EXPORT void FinishIncrementalMarking(Isolate* isolate);
V8_EXPORT bool IsGlobalInYoungGeneration(const Global<Value>& handle);
V8_EXPORT void MarkGlobalDuringMarking(Isolate* isolate,
                                       const Global<Value>& handle);
V8_EXPORT void MarkTracedDuringMarking(Isolate* isolate,
                                       const TracedReferenceBase& reference);
V8_EXPORT void SetResetHandleRecording(Isolate* isolate, uint16_t class_id);
V8_EXPORT void TakeResetHandles(Isolate* isolate,
                                std::vector<uintptr_t>* globals);
V8_EXPORT Local<Value> InnerGlobalOfProxy(Isolate* isolate,
                                          Local<Value> proxy);
V8_EXPORT bool HasPendingMicrotasks(Isolate* isolate);
V8_EXPORT bool IsPromiseHookProtectorIntact(Isolate* isolate);

}  // namespace v8

#endif  // INCLUDE_V8_GRAY_MARKING_H_
