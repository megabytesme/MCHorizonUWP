#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
// Background MTA only. Fixed package-local encrypted record; no arbitrary paths.
// Read: 0 success, 1 missing, negative error. Replace: 0 committed, negative error.
int __cdecl horizon_auth_state_read(unsigned char** data, size_t* length);
int __cdecl horizon_auth_state_replace(const unsigned char* data, size_t length);
void __cdecl horizon_auth_state_free(void* data, size_t length);
// Host reset support: reports only this process's retained lease, not whether
// another process owns the record. No authorization record is read or changed.
int __cdecl horizon_auth_state_lease_held(void);
#ifdef __cplusplus
}
#endif
