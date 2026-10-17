#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
// Returns 1 only for a complete decode without libjpeg recovery warnings.
// Cancellation returns normally after destroying all libjpeg allocations.
int cut_validate_jpeg(const unsigned char* bytes, unsigned long count,
                      char* message, size_t capacity,
                      int (*cancelled)(void*), void* context);
#ifdef __cplusplus
}
#endif
