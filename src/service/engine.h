#ifndef XPODS_SERVICE_ENGINE_H
#define XPODS_SERVICE_ENGINE_H

#include <stdint.h>
#include <stdbool.h>
#include "common/pipe_proto.h"

typedef struct wp_engine wp_engine_t;

bool wp_engine_get_guard_tripped(void);
void wp_engine_set_guard_tripped(bool on);
bool wp_engine_get_uninstalling(void);
void wp_engine_set_uninstalling(bool on);
bool wp_engine_get_waits_for_restart(void);
void wp_engine_set_waits_for_restart(bool on);
bool wp_engine_get_keep_adapter_on_stop(void);
void wp_engine_set_keep_adapter_on_stop(bool on);

bool wp_engine_hd_voice_on(uint64_t address);
bool wp_engine_restore_native(void);

wp_engine_t *wp_engine_create(void);
void wp_engine_start(wp_engine_t *e);
void wp_engine_stop(wp_engine_t *e, bool restore_native, bool os_shutdown);
void wp_engine_destroy(wp_engine_t *e);

void wp_engine_on_suspend(wp_engine_t *e);
void wp_engine_on_resume(wp_engine_t *e);

#endif /* XPODS_SERVICE_ENGINE_H */
