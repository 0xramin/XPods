#ifndef XPODS_CORE_SERVICE_PIPES_H
#define XPODS_CORE_SERVICE_PIPES_H

#include "common/win32_sync.h"
#include "common/pipe_proto.h"

/* Connects to \\.\pipe\<pipe_name> in message mode with overlapped I/O. Returns INVALID_HANDLE_VALUE on failure. */
HANDLE wp_pipe_connect(const wchar_t *pipe_name, uint32_t *out_err);
HANDLE wp_pipe_connect_ex(const wchar_t *pipe_name, bool verify_service_pid, uint32_t *out_err);

/* Overlapped message read/write; always waits for completion after CancelIoEx. */
bool wp_pipe_read_msg(HANDLE pipe, uint8_t *buf, uint32_t cap, HANDLE cancel_ev,
                      uint32_t timeout_ms, uint32_t *out_read, uint32_t *out_err);
bool wp_pipe_write_msg(HANDLE pipe, const uint8_t *buf, uint32_t len, HANDLE cancel_ev,
                       uint32_t timeout_ms, uint32_t *out_err);

/* Opens an AAP channel without paging; returns INVALID_HANDLE_VALUE with Win32 error code on failure. */
HANDLE wp_pipe_open_aap(uint64_t address, uint32_t *out_err);
HANDLE wp_pipe_open_aap_ex(const wchar_t *pipe_name, bool verify_service_pid,
                           uint64_t address, uint32_t *out_err);

#endif /* XPODS_CORE_SERVICE_PIPES_H */
