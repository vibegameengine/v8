#ifndef INCLUDE_V8_VGE_H_
#define INCLUDE_V8_VGE_H_

#include "v8-container.h"
#include "v8-context.h"
#include "v8-local-handle.h"
#include "v8-object.h"
#include "v8-script.h"
#include "v8-snapshot.h"
#include "v8config.h"

namespace v8 {
namespace vge {

enum class DataLookup {
  kAbsent,
  kOwnData,
  kOther,
};

/**
 * Looks |key| up on |object| and its prototype chain without running script.
 * kOwnData: an own data property, its value is stored in |out|.
 * kAbsent: no property of that name anywhere on the chain.
 * kOther: anything else (an accessor, an inherited property, an interceptor,
 * a proxy or an access check on the way).
 */
V8_EXPORT DataLookup LookupDataProperty(Local<Context> context,
                                        Local<Object> object, Local<Name> key,
                                        Local<Value>* out);

/**
 * LookupDataProperty for several keys at once. Each value is the own data
 * property's value, or empty when no property of that name exists anywhere on
 * the chain. Returns false as soon as a key finds anything else. Values are
 * created in the caller's HandleScope.
 */
V8_EXPORT bool ReadDataProperties(Local<Context> context, Local<Object> object,
                                  const Local<Name>* keys, size_t count,
                                  Local<Value>* values);

/**
 * Whether |key| is an own native data property of |object| (an accessor set
 * with SetNativeDataProperty) whose getter is |getter|.
 */
V8_EXPORT bool IsNativeDataPropertyWith(Local<Context> context,
                                        Local<Object> object, Local<Name> key,
                                        AccessorNameGetterCallback getter);

enum class FastArrayResult {
  kFinished,
  kBreak,
  kNotFast,
  kException,
};

/**
 * The fast path of Array::Iterate alone: calls |callback| for every element
 * when the array has no accessors and its prototype chain has no elements
 * (holes read as undefined), and returns kNotFast without touching the array
 * otherwise. It never runs script.
 */
/**
 * Gives |target| the map of |exemplar| when that map is reached from
 * |target|'s map by transitions that each add one accessor-constant property
 * (no fields), so |target| ends up with the same accessors as |exemplar|.
 * Returns false and leaves |target| untouched otherwise. It never runs script.
 */
V8_EXPORT bool AdoptAccessorMap(Local<Object> target, Local<Object> exemplar);

V8_EXPORT void MarkAsPrototype(Local<Object> object);

V8_EXPORT Local<Value> ApiFunctionData(Local<Function> function);

V8_EXPORT uintptr_t TopmostJavaScriptFrame(Isolate* isolate);

V8_EXPORT bool StartIncrementalGarbageCollection(Isolate* isolate,
                                                 bool reduce_memory);

V8_EXPORT Local<Data> ScriptHostDefinedOptions(Local<UnboundScript> script);

V8_EXPORT Local<Data> ScriptHostDefinedOptions(
    Local<UnboundModuleScript> script);

V8_EXPORT void RunStreamedScriptTask(Isolate* isolate,
                                     ScriptCompiler::StreamedSource* source,
                                     size_t stack_quota_bytes = 0);

V8_EXPORT bool StreamedScriptHasError(
    const ScriptCompiler::StreamedSource* source);

V8_EXPORT MaybeLocal<UnboundScript> CompileStreamedUnboundScript(
    Isolate* isolate, ScriptCompiler::StreamedSource* source,
    Local<String> full_source_string, const ScriptOrigin& origin);

using ExternalOneByteSliceReader =
    bool (*)(const String::ExternalOneByteStringResource* resource,
             size_t offset, size_t length, uint8_t* dst);
using ExternalTwoByteSliceReader =
    bool (*)(const String::ExternalStringResource* resource, size_t offset,
             size_t length, uint16_t* dst);

V8_EXPORT void SetExternalSourceSliceReaders(
    ExternalOneByteSliceReader one_byte_reader,
    ExternalTwoByteSliceReader two_byte_reader);

V8_EXPORT bool TryReadExternalOneByteSlice(
    const String::ExternalOneByteStringResource* resource, size_t offset,
    size_t length, uint8_t* dst);

V8_EXPORT bool TryReadExternalTwoByteSlice(
    const String::ExternalStringResource* resource, size_t offset,
    size_t length, uint16_t* dst);

V8_EXPORT FastArrayResult IterateFastArray(Local<Context> context,
                                           Local<Array> array,
                                           Array::IterationCallback callback,
                                           void* callback_data);

struct SharedMemoryStats {
  uintptr_t code_range_base = 0;
  size_t code_range_size = 0;
  uintptr_t embedded_blob_code = 0;
  size_t embedded_blob_code_size = 0;
  bool embedded_blob_in_shared_image = false;
  uintptr_t cage_base = 0;
  uintptr_t ro_space_base = 0;
  size_t ro_space_bytes = 0;
  bool ro_space_mapped_shared = false;
};

V8_EXPORT void* CreateSharedReadOnlySnapshotSection(
    Isolate* isolate, const StartupData* snapshot_blob);

V8_EXPORT bool ImportSharedReadOnlySnapshotSection(
    void* section_handle, StartupData* out_snapshot_blob);

V8_EXPORT SharedMemoryStats GetSharedMemoryStats(Isolate* isolate);

V8_EXPORT MaybeLocal<String> NewStringFromUtf16Compress(
    Isolate* isolate, const uint16_t* chars, uint32_t length);

V8_EXPORT bool TryGetFlatOneByteSpan(Local<String> string,
                                     const uint8_t** out_data,
                                     uint32_t* out_length);

V8_EXPORT Local<Object> CloneAndWrap(Isolate* isolate,
                                     Local<Object> boilerplate, void* wrappable,
                                     CppHeapPointerTag tag);

}  // namespace vge
}  // namespace v8

#endif  // INCLUDE_V8_VGE_H_
