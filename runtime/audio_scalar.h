#pragma once
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
bool kernel_audio_scalar6c(uint64_t address, unsigned width, uint64_t *value);
#ifdef __cplusplus
}
#endif
