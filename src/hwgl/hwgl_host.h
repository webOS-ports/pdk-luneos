/* SPDX-License-Identifier: Apache-2.0 */
/* The decoder's side of the wire, used by generated and hand-written code. */
#ifndef HWGL_HOST_H
#define HWGL_HOST_H
#include <stddef.h>
#include <stdint.h>

struct hwgl_rd;
uint32_t hwgl_rd32(struct hwgl_rd *r);
float hwgl_rdf(struct hwgl_rd *r);
const void *hwgl_rd_blob(struct hwgl_rd *r, size_t *n);
void *hwgl_rd_out(struct hwgl_rd *r);
int hwgl_rd_bad(const struct hwgl_rd *r);
int hwgl_host_fail(struct hwgl_rd *r, const char *what);
void hwgl_reply_begin(struct hwgl_rd *r);
void hwgl_reply32(struct hwgl_rd *r, uint32_t v);
void hwgl_reply_blob(struct hwgl_rd *r, const void *p, size_t n);
void hwgl_reply_outs(struct hwgl_rd *r);
void hwgl_reply_end(struct hwgl_rd *r);
/* The current context's API, 0 for GLES 1 and 1 for GLES 2: a name both
 * define must come from that API's library. Through libhybris, the GLES 2
 * library's entry point under a GLES 1 context jumps through an empty slot. */
int hwgl_host_api(void);
extern const char *const hwgl_gen_op_names[];
void *hwgl_host_proc_api(const char *name, int api);
/* The decoder found no function for a call: it does nothing (logged once). */
void hwgl_host_missing(const char *name);
int hwgl_host_dispatch_gen(uint32_t op, struct hwgl_rd *r);
#endif
