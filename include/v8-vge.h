#ifndef INCLUDE_V8_VGE_H_
#define INCLUDE_V8_VGE_H_

#include "v8-container.h"
#include "v8-context.h"
#include "v8-local-handle.h"
#include "v8-object.h"
#include "v8-script.h"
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

V8_EXPORT FastArrayResult IterateFastArray(Local<Context> context,
                                           Local<Array> array,
                                           Array::IterationCallback callback,
                                           void* callback_data);

}  // namespace vge
}  // namespace v8

#endif  // INCLUDE_V8_VGE_H_
