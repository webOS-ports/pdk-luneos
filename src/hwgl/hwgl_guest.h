/* SPDX-License-Identifier: Apache-2.0 */
/* The encoder's side of the wire, used by generated and hand-written code. */
#ifndef HWGL_GUEST_H
#define HWGL_GUEST_H
#include <stddef.h>
#include <stdint.h>

void hwgl_lock(void);
void hwgl_unlock(void);
void hwgl_begin(uint32_t op);
void hwgl_put32(uint32_t v);
void hwgl_putf(float v);
void hwgl_put_blob(const void *p, size_t n);
void hwgl_put_out(const void *p, size_t n);
void hwgl_end(void);
void hwgl_call(void);                 /* flush, then read the answer */
uint32_t hwgl_get32(void);
void hwgl_get_out(void *p, size_t n);
size_t hwgl_get_blob(void *p, size_t cap); /* returns the length sent */
void hwgl_unimpl(const char *what);
#endif
