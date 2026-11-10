#ifndef INCLUDE_V8_BLOCKING_WAIT_H_
#define INCLUDE_V8_BLOCKING_WAIT_H_

#include "v8config.h"

namespace v8 {

class Isolate;

using BlockingWaitCallback = void (*)(void* data, bool starting);

V8_EXPORT void SetBlockingWaitCallback(Isolate* isolate,
                                       BlockingWaitCallback callback,
                                       void* data);

}  // namespace v8

#endif  // INCLUDE_V8_BLOCKING_WAIT_H_
