#pragma once
#include "pixma_scan.h"
#include "jpeg_enc.h"
// Returns NULL on success or a static, JSON-safe diagnostic.
const char *et_scan(const pixma_io_t *io, const pixma_params_t *p, jpeg_write_fn emit,
                    volatile bool *cancel, volatile int *lines, int *stage);
