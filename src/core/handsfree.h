#ifndef XPODS_CORE_HANDSFREE_H
#define XPODS_CORE_HANDSFREE_H

#include "common/win32_sync.h"

extern const GUID WP_GUID_HFP_SERVICE;

bool wp_handsfree_is_enabled(uint64_t address);

/* Returns 0 on success, else Win32 error code (ERROR_NOT_FOUND if unpaired). */
uint32_t wp_handsfree_set_enabled(uint64_t address, bool enabled,
                                  void (*changing)(void *ctx), void *ctx);

#endif /* XPODS_CORE_HANDSFREE_H */
