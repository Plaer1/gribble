/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Native callers only. Both inputs are NUL-terminated UTF-8, never JNI modified
// UTF-8. Use a private absolute SQLite path distinct from web storage. Serialize
// local grant changes with effect dispatch. See README.md for the JSON contract.
char* gribble_pairing_call(char const* db_path, char const* json);
void gribble_pairing_free(char* response);

#ifdef __cplusplus
}
#endif
