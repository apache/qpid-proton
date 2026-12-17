/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 *
 */

/* Fuzzer: the byte stream a malicious TLS *server* sends to a proton TLS
 * *client* (pn_tls API, c/src/tls/openssl.c). Nothing ships that module today
 * (2323 lines absent from every coverage report), so the whole new TLS stack
 * - record layer framing, handshake message parsing, certificate handling,
 * key scheduling and the OpenSSL BIO glue - is unreached by fuzzing.
 *
 * Threat model: untrusted input = the whole fuzz buffer, fed verbatim as the
 * server's TLS records via pn_tls_give_decrypt_input_buffers(). The client is
 * configured with PN_TLS_ANONYMOUS_PEER so no trust store is needed and every
 * malformed certificate/handshake the mutator invents is parsed by product
 * code instead of being rejected before the handshake. Bugs sought: memory
 * safety in record/handshake parsing, leaks across pn_tls_process calls.
 * Deterministic: no network, no threads, no wall clock; all outputs are
 * drained into static arenas with bounded loops.
 */

#define PROTON_DECLARE_STATIC

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <proton/raw_connection.h>
#include <proton/tls.h>

#include "libFuzzingEngine.h"

#define CHUNK_MAX 4096
#define MAX_CHUNKS 64
#define OUT_BUF_CAP 16384
#define OUT_BUFS 4
#define DRAIN_MAX 64

static char chunk_arena[CHUNK_MAX];
static char out_arena[OUT_BUFS * OUT_BUF_CAP];

/* The config is stateless and expensive to build; create it once. Each
 * pn_tls_t session is still per-iteration, so no cross-input state leaks. */
static pn_tls_config_t *g_cfg = NULL;

static pn_tls_config_t *get_cfg(void) {
  if (g_cfg == NULL) {
    g_cfg = pn_tls_config(PN_TLS_MODE_CLIENT);
    if (g_cfg != NULL) {
      /* attacker position: a hostile server; parse it, do not verify it */
      (void)pn_tls_config_set_peer_authentication(g_cfg, PN_TLS_ANONYMOUS_PEER, NULL);
    }
  }
  return g_cfg;
}

int LLVMFuzzerTestOneInput(const uint8_t *Data, size_t Size) {
  pn_tls_config_t *cfg = get_cfg();
  if (cfg == NULL) return 0;
  pn_tls_t *tls = pn_tls(cfg);
  if (tls == NULL) return 0;
  if (pn_tls_start(tls) != 0) {
    pn_tls_free(tls);
    return 0;
  }

  pn_raw_buffer_t scratch[DRAIN_MAX];
  /* discard the client hello the start produced */
  for (int i = 0; i < DRAIN_MAX; i++) {
    if (pn_tls_take_encrypt_output_buffers(tls, scratch, OUT_BUFS) == 0) break;
  }

  size_t pos = 0;
  int chunks = 0;
  while (pos < Size && chunks < MAX_CHUNKS) {
    if (pn_tls_get_session_error(tls) != 0) break;
    if (pn_tls_is_input_closed(tls)) break;

    if (pn_tls_need_decrypt_output_buffers(tls)) {
      pn_raw_buffer_t ob[OUT_BUFS];
      for (int i = 0; i < OUT_BUFS; i++) {
        ob[i].context = 0;
        ob[i].bytes = out_arena + (size_t)i * OUT_BUF_CAP;
        ob[i].capacity = OUT_BUF_CAP;
        ob[i].size = 0;
        ob[i].offset = 0;
      }
      (void)pn_tls_give_decrypt_output_buffers(tls, ob, OUT_BUFS);
    }

    size_t n = Size - pos;
    if (n > CHUNK_MAX) n = CHUNK_MAX;
    memcpy(chunk_arena, Data + pos, n);
    pn_raw_buffer_t inb;
    inb.context = 0;
    inb.bytes = chunk_arena;
    inb.capacity = (uint32_t)n;
    inb.size = (uint32_t)n;
    inb.offset = 0;
    if (pn_tls_give_decrypt_input_buffers(tls, &inb, 1) != 1) break;

    (void)pn_tls_process(tls);

    for (int i = 0; i < DRAIN_MAX; i++) {
      if (pn_tls_take_decrypt_input_buffers(tls, scratch, OUT_BUFS) == 0) break;
    }
    for (int i = 0; i < DRAIN_MAX; i++) {
      if (pn_tls_take_decrypt_output_buffers(tls, scratch, OUT_BUFS) == 0) break;
    }
    for (int i = 0; i < DRAIN_MAX; i++) {
      if (pn_tls_take_encrypt_output_buffers(tls, scratch, OUT_BUFS) == 0) break;
    }
    pos += n;
    chunks++;
  }

  (void)pn_tls_stop(tls);
  pn_tls_free(tls);
  return 0;
}
