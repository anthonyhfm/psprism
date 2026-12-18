#include <pthread.h>

extern "C" int __real_pthread_create(pthread_t *, const pthread_attr_t *,
                                     void *(*)(void *), void *);

// libctru's default 32 KiB pthread stack does not fit Refract's guest execution
// and nested HLE dispatch. Explicit stack sizes belong to the caller.
extern "C" int __wrap_pthread_create(pthread_t *thread,
                                     const pthread_attr_t *attributes,
                                     void *(*entry)(void *), void *argument) {
  if (attributes)
    return __real_pthread_create(thread, attributes, entry, argument);
  pthread_attr_t options;
  auto result = pthread_attr_init(&options);
  if (result)
    return result;
  result = pthread_attr_setstacksize(&options, 256 * 1024);
  if (!result)
    result = __real_pthread_create(thread, &options, entry, argument);
  pthread_attr_destroy(&options);
  return result;
}
