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

/* Fuzzer: the byte stream an untrusted AMQP *client* sends to a proton
 * *server* transport doing SASL auth. No shipped harness plays the server
 * role today (sasl.c is 680/686 lines dark, default_sasl.c 120/120), so the
 * whole server-side SASL handshake state machine and its credential parsing
 * are unreached by fuzzing.
 *
 * Threat model: untrusted input = the whole fuzz buffer, fed as client wire
 * bytes. Trust boundary: protocol-header autodetect (autodetect.c/framing.c),
 * the SASL frame consumers in sasl.c (mechanism negotiation, INITIATE/
 * RESPONSE parsing), the built-in mechanism implementations in default_sasl.c
 * (PLAIN username/password splitting, ANONYMOUS, EXTERNAL), and the server
 * frame generators (MECHANISMS/CHALLENGE/OUTCOME emission), plus the
 * post-auth AMQP frame path through dispatcher/engine for a bound server
 * connection. Bugs sought: memory safety in SASL parsing, auth-logic
 * bypasses, leaks.
 *
 * The fuzz buffer is fed verbatim; no framing of our own is imposed, so the
 * mutator faces exactly the wire gates a real attacker faces. The transport
 * is bound to a connection (with a collector whose events are drained) like
 * every real server accept path, so the API contract matches production.
 * Deterministic: no network, no threads, no wall clock; output frames are
 * drained and discarded with bounded loops.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <proton/connection.h>
#include <proton/event.h>
#include <proton/sasl.h>
#include <proton/transport.h>

#include "libFuzzingEngine.h"

#define MAX_CHUNK 4096
#define DRAIN_ROUNDS 32
#define MAX_EVENTS 128

static char scratch[MAX_CHUNK];

int LLVMFuzzerTestOneInput(const uint8_t *Data, size_t Size) {
  pn_transport_t *t = pn_transport();
  pn_transport_set_server(t);
  pn_sasl_t *s = pn_sasl(t);
  pn_sasl_allowed_mechs(s, "PLAIN ANONYMOUS EXTERNAL");

  /* a real server always has a bound connection before AMQP frames flow */
  pn_connection_t *conn = pn_connection();
  pn_collector_t *col = pn_collector();
  pn_connection_collect(conn, col);
  pn_transport_bind(t, conn);

  size_t pos = 0;
  while (pos < Size) {
    size_t n = Size - pos;
    if (n > MAX_CHUNK) n = MAX_CHUNK;
    memcpy(scratch, Data + pos, n);
    size_t fed = 0;
    while (fed < n) {
      ssize_t cap = pn_transport_capacity(t);
      if (cap <= 0) break;
      char *tail = pn_transport_tail(t);
      if (tail == NULL) break;
      size_t c = (n - fed < (size_t)cap) ? (n - fed) : (size_t)cap;
      memcpy(tail, scratch + fed, c);
      if (pn_transport_process(t, c) < 0) {
        fed = n;
        break;
      }
      fed += c;
    }
    for (int i = 0; i < DRAIN_ROUNDS; i++) {
      ssize_t p = pn_transport_pending(t);
      if (p <= 0) break;
      pn_transport_pop(t, (size_t)p);
    }
    for (int i = 0; i < MAX_EVENTS && pn_collector_peek(col) != NULL; i++) {
      pn_collector_pop(col);
    }
    if (pn_transport_closed(t)) break;
    pos += fed;
    /* if the transport stalled (no capacity, no error), skip ahead */
    if (fed == 0) pos++;
  }

  /* EOF from the client side */
  pn_transport_close_tail(t);
  for (int i = 0; i < DRAIN_ROUNDS; i++) {
    ssize_t p = pn_transport_pending(t);
    if (p <= 0) break;
    pn_transport_pop(t, (size_t)p);
  }
  for (int i = 0; i < MAX_EVENTS && pn_collector_peek(col) != NULL; i++) {
    pn_collector_pop(col);
  }
  pn_transport_close_head(t);
  pn_transport_unbind(t);
  pn_transport_free(t);
  pn_connection_free(conn);
  pn_collector_free(col);
  return 0;
}
