/*
 *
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

#include "./pn_test.hpp"

#include <proton/codec.h>
#include <proton/engine.h>
#include <cstring>
#include <string>

using namespace pn_test;

// push data from one transport to another
static int xfer(pn_transport_t *src, pn_transport_t *dest) {
  ssize_t out = pn_transport_pending(src);
  if (out > 0) {
    ssize_t in = pn_transport_capacity(dest);
    if (in > 0) {
      size_t count = (size_t)((out < in) ? out : in);
      pn_transport_push(dest, pn_transport_head(src), count);
      pn_transport_pop(src, count);
      return (int)count;
    }
  }
  return 0;
}

// transfer all available data between two transports
static int pump(pn_transport_t *t1, pn_transport_t *t2) {
  int total = 0;
  int work;
  do {
    work = xfer(t1, t2) + xfer(t2, t1);
    total += work;
  } while (work);
  return total;
}

// handle state changes of the endpoints
static void process_endpoints(pn_connection_t *conn) {
  pn_session_t *ssn = pn_session_head(conn, PN_LOCAL_UNINIT);
  while (ssn) {
    // fprintf(stderr, "Opening session %p\n", (void*)ssn);
    pn_session_open(ssn);
    ssn = pn_session_next(ssn, PN_LOCAL_UNINIT);
  }

  pn_link_t *link = pn_link_head(conn, PN_LOCAL_UNINIT);
  while (link) {
    pn_link_open(link);
    link = pn_link_next(link, PN_LOCAL_UNINIT);
  }

  link = pn_link_head(conn, PN_LOCAL_ACTIVE | PN_REMOTE_CLOSED);
  while (link) {
    pn_link_close(link);
    link = pn_link_next(link, PN_LOCAL_ACTIVE | PN_REMOTE_CLOSED);
  }

  ssn = pn_session_head(conn, PN_LOCAL_ACTIVE | PN_REMOTE_CLOSED);
  while (ssn) {
    pn_session_close(ssn);
    ssn = pn_session_next(ssn, PN_LOCAL_ACTIVE | PN_REMOTE_CLOSED);
  }
}

// bring up a session and a link between the two connections
static void test_setup(pn_connection_t *c1, pn_transport_t *t1,
                       pn_connection_t *c2, pn_transport_t *t2) {
  pn_connection_open(c1);
  pn_connection_open(c2);

  pn_session_t *s1 = pn_session(c1);
  pn_session_open(s1);

  pn_link_t *tx = pn_sender(s1, "sender");
  pn_link_open(tx);

  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }

  // session and link should be up, c2 should have a receiver link:

  REQUIRE(pn_session_state(s1) == (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(pn_link_state(tx) == (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));

  pn_link_t *rx = pn_link_head(c2, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(rx);
  REQUIRE(pn_link_is_receiver(rx));
}

// test that free'ing the connection should free all contained
// resources (session, links, deliveries)
TEST_CASE("engine_free_connection") {
  pn_connection_t *c1 = pn_connection();
  pn_transport_t *t1 = pn_transport();
  pn_transport_bind(t1, c1);

  pn_connection_t *c2 = pn_connection();
  pn_transport_t *t2 = pn_transport();
  pn_transport_set_server(t2);
  pn_transport_bind(t2, c2);

  // pn_transport_trace(t1, PN_TRACE_FRM);
  test_setup(c1, t1, c2, t2);

  pn_link_t *tx = pn_link_head(c1, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(tx);
  pn_link_t *rx = pn_link_head(c2, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(rx);

  // transfer some data across the link:
  pn_link_flow(rx, 10);
  pn_delivery_t *d1 = pn_delivery(tx, pn_dtag("tag-1", 6));
  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }
  REQUIRE(pn_delivery_writable(d1));
  pn_link_send(tx, "ABC", 4);
  pn_link_advance(tx);

  // now free the connection, but keep processing the transport
  process_endpoints(c1);
  pn_connection_free(c1);
  while (pump(t1, t2)) {
    process_endpoints(c2);
  }

  // delivery should have transfered:
  REQUIRE(pn_link_current(rx));
  REQUIRE(pn_delivery_readable(pn_link_current(rx)));

  pn_transport_unbind(t1);
  pn_transport_free(t1);

  pn_connection_free(c2);
  pn_transport_unbind(t2);
  pn_transport_free(t2);
}

TEST_CASE("engine_free_session") {
  pn_connection_t *c1 = pn_connection();
  pn_transport_t *t1 = pn_transport();
  pn_transport_bind(t1, c1);

  pn_connection_t *c2 = pn_connection();
  pn_transport_t *t2 = pn_transport();
  pn_transport_set_server(t2);
  pn_transport_bind(t2, c2);

  // pn_transport_trace(t1, PN_TRACE_FRM);
  test_setup(c1, t1, c2, t2);

  pn_session_t *ssn = pn_session_head(c1, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(ssn);
  pn_link_t *tx = pn_link_head(c1, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(tx);
  pn_link_t *rx = pn_link_head(c2, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(rx);

  // prepare for transfer: request some credit
  pn_link_flow(rx, 10);
  pn_delivery_t *d1 = pn_delivery(tx, pn_dtag("tag-1", 6));
  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }
  REQUIRE(pn_delivery_writable(d1));

  // send some data, but also close the session:
  pn_link_send(tx, "ABC", 4);
  pn_link_advance(tx);

  pn_session_close(ssn);
  pn_session_free(ssn);

  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }

  // delivery should have transfered:
  REQUIRE(pn_link_current(rx));
  REQUIRE(pn_delivery_readable(pn_link_current(rx)));

  // c2's session should see the close:
  pn_session_t *ssn2 = pn_session_head(c2, 0);
  REQUIRE(ssn2);
  REQUIRE(pn_session_state(ssn2) == (PN_LOCAL_CLOSED | PN_REMOTE_CLOSED));

  pn_transport_unbind(t1);
  pn_transport_free(t1);
  pn_connection_free(c1);

  pn_transport_unbind(t2);
  pn_transport_free(t2);
  pn_connection_free(c2);
}

TEST_CASE("engine_free_link)") {
  pn_connection_t *c1 = pn_connection();
  pn_transport_t *t1 = pn_transport();
  pn_transport_bind(t1, c1);

  pn_connection_t *c2 = pn_connection();
  pn_transport_t *t2 = pn_transport();
  pn_transport_set_server(t2);
  pn_transport_bind(t2, c2);

  // pn_transport_trace(t1, PN_TRACE_FRM);
  test_setup(c1, t1, c2, t2);

  pn_link_t *tx = pn_link_head(c1, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(tx);
  pn_link_t *rx = pn_link_head(c2, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(rx);

  // prepare for transfer: request some credit
  pn_link_flow(rx, 10);
  pn_delivery_t *d1 = pn_delivery(tx, pn_dtag("tag-1", 6));
  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }
  REQUIRE(pn_delivery_writable(d1));

  // send some data, then close and destroy the link:
  pn_link_send(tx, "ABC", 4);
  pn_link_advance(tx);

  pn_link_close(tx);
  pn_link_free(tx);

  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }

  // the data transfer will complete and the link close
  // should have been sent to the peer
  REQUIRE(pn_link_current(rx));
  REQUIRE(pn_link_state(rx) == (PN_LOCAL_CLOSED | PN_REMOTE_CLOSED));

  pn_transport_unbind(t1);
  pn_transport_free(t1);
  pn_connection_free(c1);

  pn_transport_unbind(t2);
  pn_transport_free(t2);
  pn_connection_free(c2);
}

// regression test fo PROTON-1466 - confusion between links with prefix names
TEST_CASE("engine_link_name_prefix)") {
  pn_connection_t *c1 = pn_connection();
  pn_transport_t *t1 = pn_transport();
  pn_transport_bind(t1, c1);

  pn_connection_t *c2 = pn_connection();
  pn_transport_t *t2 = pn_transport();
  pn_transport_set_server(t2);
  pn_transport_bind(t2, c2);

  pn_connection_open(c1);
  pn_connection_open(c2);

  pn_session_t *s1 = pn_session(c1);
  pn_session_open(s1);

  pn_link_t *l = pn_receiver(s1, "l");
  pn_link_open(l);
  pn_link_t *lll = pn_receiver(s1, "lll");
  pn_link_open(lll);
  pn_link_t *ll = pn_receiver(s1, "ll");
  pn_link_open(ll);

  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }

  // session and link should be up, c2 should have a receiver link:
  REQUIRE(pn_session_state(s1) == (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(pn_link_state(l) == (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(pn_link_state(lll) == (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(pn_link_state(ll) == (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));

  pn_link_t *r = pn_link_head(c2, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(std::string("l") == pn_link_name(r));
  r = pn_link_next(r, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(std::string("lll") == pn_link_name(r));
  r = pn_link_next(r, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(std::string("ll") == pn_link_name(r));

  pn_transport_unbind(t1);
  pn_transport_free(t1);
  pn_connection_free(c1);

  pn_transport_unbind(t2);
  pn_transport_free(t2);
  pn_connection_free(c2);
}


TEST_CASE("link_properties)") {
  pn_connection_t *c1 = pn_connection();
  pn_transport_t *t1 = pn_transport();
  pn_transport_bind(t1, c1);

  pn_connection_t *c2 = pn_connection();
  pn_transport_t *t2 = pn_transport();
  pn_transport_set_server(t2);
  pn_transport_bind(t2, c2);

  pn_connection_open(c1);
  pn_connection_open(c2);

  pn_session_t *s1 = pn_session(c1);
  pn_session_open(s1);

  pn_link_t *rx = pn_receiver(s1, "props");
  pn_data_t *props = pn_link_properties(rx);
  REQUIRE(props != NULL);

  pn_data_clear(props);
  pn_data_fill(props, "{S[iii]SI}", "foo", 1, 987, 3, "bar", 965);
  pn_link_open(rx);

  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }

  // session and link should be up, c2 should have a sender link:
  REQUIRE(pn_link_state(rx) == (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(pn_link_remote_properties(rx) == NULL);

  pn_link_t *tx = pn_link_head(c2, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));

  REQUIRE(pn_link_remote_properties(tx) != NULL);
  CHECK("{\"foo\"=[1, 987, 3], \"bar\"=965}" == pn_test::inspect(pn_link_remote_properties(tx)));

  pn_transport_unbind(t1);
  pn_transport_free(t1);
  pn_connection_free(c1);

  pn_transport_unbind(t2);
  pn_transport_free(t2);
  pn_connection_free(c2);
}

static ssize_t link_send(pn_link_t *s, size_t n) {
  char buf[5120];
  if (n > 5120) return PN_ARG_ERR;
  memset(buf, 'x', n);
  return pn_link_send(s, buf, n);
}

static ssize_t link_recv(pn_link_t *r, size_t n) {
  char buf[5120];
  if (n > 5120) return PN_ARG_ERR;
  return pn_link_recv(r, buf, n);
}

TEST_CASE("session_capacity") {
  pn_connection_t *c1 = pn_connection();
  pn_transport_t *t1 = pn_transport();
  pn_transport_bind(t1, c1);

  pn_connection_t *c2 = pn_connection();
  pn_transport_t *t2 = pn_transport();
  pn_transport_set_server(t2);
  // Use 1K max frame size for test.
  pn_transport_set_max_frame(t2, 1024);
  pn_transport_bind(t2, c2);

  pn_connection_open(c1);
  pn_connection_open(c2);

  pn_session_t *s1 = pn_session(c1);
  REQUIRE(pn_session_get_incoming_capacity(s1) == 0);
  pn_session_open(s1);  

  pn_link_t *tx = pn_sender(s1, "tx");
  pn_link_open(tx);

  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }

  // session and link should be up, c2 should have a receiver link:
  REQUIRE(pn_link_state(tx) == (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  pn_session_t *s2 = pn_session_head(c2, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  pn_link_t *rx = pn_link_head(c2, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(s2 != NULL);
  REQUIRE(rx != NULL);

  REQUIRE(pn_session_get_incoming_capacity(s2) == 0);

  // Don't count partial max frame.
  pn_session_set_incoming_capacity(s2, (1024 * 4) + 512); // 4.5 max frame
  pn_link_flow(rx, 1);
  while (pump(t1, t2));
  REQUIRE(pn_session_remote_incoming_window(s1) == 4);
  REQUIRE(pn_link_credit(tx) > 0);

  // Send frames and check window.

  // This is complicated by messy accounting: max_frame_size is a proxy for frames buffered on the
  // receiver side, but payload per transfer frame is strictly less than max frame size due to
  // frame headers.  Only the first transfer of a delivery carries delivery-id, delivery-tag and
  // message-format; continuation transfers omit them, so their performative is smaller and they
  // carry correspondingly more payload.  For this test, with a 6 byte delivery-tag, 997 bytes of
  // payload fit in the first 1024 byte transfer frame and 1004 bytes in each continuation frame.
  // Senders and receivers count/update frames a bit differently.

  size_t firstfrm = 997;
  size_t contfrm = 1004;
  size_t onefrm = contfrm;
  size_t fourfrm = firstfrm + 3 * contfrm;
  size_t fivefrm = firstfrm + 4 * contfrm;

  pn_delivery_t *d1 = pn_delivery(tx, pn_dtag("tag-1", 6));
  REQUIRE(link_send(tx, fivefrm) == (ssize_t) fivefrm);
  while (pump(t1, t2));
  // Expect 4 frames sent and 1 remaining, window 0
  pn_delivery_t *d2 = pn_link_current(rx);
  REQUIRE(d2);
  REQUIRE(pn_delivery_pending(d2) == fourfrm);
  REQUIRE(pn_delivery_partial(d2));
  REQUIRE(pn_delivery_pending(d1) == onefrm);
  REQUIRE(pn_session_remote_incoming_window(s1) == 0);

  // Extract 3 frames.  tx can send remaining bytes.
  REQUIRE(link_recv(rx, 3072) == 3072);
  while (pump(t1, t2));
  // Window should be 2
  REQUIRE(pn_delivery_pending(d1) == 0);
  int remaining = pn_delivery_pending(d2);
  REQUIRE(link_recv(rx, 5120) == remaining);
  while (pump(t1, t2));

  pn_transport_unbind(t1);
  pn_transport_free(t1);
  pn_connection_free(c1);

  pn_transport_unbind(t2);
  pn_transport_free(t2);
  pn_connection_free(c2);
}

TEST_CASE("session_window") {
  // 1 = client/sender, 2=server/receiver
  // "a" = default lwm, "b" = user specified lwm
  pn_connection_t *c1 = pn_connection();
  pn_transport_t *t1 = pn_transport();
  pn_transport_bind(t1, c1);

  pn_connection_t *c2 = pn_connection();
  pn_transport_t *t2 = pn_transport();
  pn_transport_set_server(t2);
  // Use 1K max frame size for test.
  pn_transport_set_max_frame(t2, 1024);
  pn_transport_bind(t2, c2);
  pn_connection_open(c1);
  pn_connection_open(c2);

  // s0 not used for transfers, only for non-runtime checks.
  pn_session_t *s0 = pn_session(c1);
  REQUIRE(pn_session_incoming_window(s0) == 0);
  REQUIRE(pn_session_incoming_window_lwm(s0) == 0);
  // Incoming window arg 0
  REQUIRE(pn_session_set_incoming_window_and_lwm(s0, 0, 0) == PN_ARG_ERR);
  // lwm > incoming window
  REQUIRE(pn_session_set_incoming_window_and_lwm(s0, 5, 6) == PN_ARG_ERR);
  REQUIRE(pn_session_set_incoming_window_and_lwm(s0, 6, 5) == 0);
  pn_session_open(s0);
  // Check can't change after open
  REQUIRE(pn_session_set_incoming_window_and_lwm(s0, 7, 3) == PN_STATE_ERR);
  REQUIRE(pn_session_incoming_window(s0) == 6);
  REQUIRE(pn_session_incoming_window_lwm(s0) == 5);

  // Set up sessions for transfers
  pn_session_t *s2a = pn_session(c2);
  pn_session_t *s2b = pn_session(c2);
  // Test relies on knowing implemented default lwm is ((max_incoming_window + 1) / 2)
  REQUIRE(pn_session_set_incoming_window_and_lwm(s2a, 4, 0) == 0); // lwm will be 2
  REQUIRE(pn_session_set_incoming_window_and_lwm(s2b, 4, 3) == 0);
  pn_link_t *rxa = pn_receiver(s2a, "linka");
  pn_link_t *rxb = pn_receiver(s2b, "linkb");
  pn_session_open(s2a);
  pn_session_open(s2b);
  pn_link_open(rxa);
  pn_link_open(rxb);
  pn_link_flow(rxa, 1);
  pn_link_flow(rxb, 1);


  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }

  // sessions and links should be up, c2 should have two receiver links
  REQUIRE(pn_link_state(rxa) == (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(pn_link_state(rxb) == (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  pn_link_t *txa = pn_link_head(c1, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(strcmp("linka", pn_link_name(txa)) == 0);
  pn_link_t *txb = pn_link_next(txa, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(strcmp("linkb", pn_link_name(txb)) == 0);
  pn_session_t *s1a = pn_link_session(txa);
  pn_session_t *s1b = pn_link_session(txb);
  REQUIRE(pn_session_remote_incoming_window(s1a) == 4);
  REQUIRE(pn_session_remote_incoming_window(s1b) == 4);

  // Send frames and check window.

  // This is complicated by messy accounting: max_frame_size is a proxy for frames buffered on the
  // receiver side, but payload per transfer frame is strictly less than max frame size due to
  // frame headers.  Only the first transfer of a delivery carries delivery-id, delivery-tag and
  // message-format; continuation transfers omit them, so their performative is smaller and they
  // carry correspondingly more payload.  For this test, with a 6 byte delivery-tag, 997 bytes of
  // payload fit in the first 1024 byte transfer frame and 1004 bytes in each continuation frame.
  // Senders and receivers count/update frames a bit differently.

  size_t firstfrm = 997;
  size_t contfrm = 1004;
  size_t onefrm = contfrm;
  size_t fourfrm = firstfrm + 3 * contfrm;
  size_t fivefrm = firstfrm + 4 * contfrm;

  REQUIRE(pn_link_credit(txa) > 0);
  REQUIRE(pn_link_credit(txb) > 0);
  pn_delivery_t *dta1 = pn_delivery(txa, pn_dtag("dt-a1", 6));
  pn_delivery_t *dtb1 = pn_delivery(txb, pn_dtag("dt-b1", 6));
  REQUIRE(link_send(txa, fivefrm) == (ssize_t) fivefrm);
  REQUIRE(link_send(txb, fivefrm) == (ssize_t) fivefrm);
  while (pump(t1, t2));

  // Expect 4 frames sent and 1 remaining, window 0
  // linka
  pn_delivery_t *dra1 = pn_link_current(rxa);
  REQUIRE(dra1);
  REQUIRE(pn_delivery_pending(dra1) == fourfrm);
  REQUIRE(pn_delivery_partial(dra1));
  REQUIRE(pn_delivery_pending(dta1) == onefrm);
  REQUIRE(pn_session_remote_incoming_window(s1a) == 0);
  // linkb
  pn_delivery_t *drb1 = pn_link_current(rxb);
  REQUIRE(drb1);
  REQUIRE(pn_delivery_pending(drb1) == fourfrm);
  REQUIRE(pn_delivery_partial(drb1));
  REQUIRE(pn_delivery_pending(dtb1) == onefrm);
  REQUIRE(pn_session_remote_incoming_window(s1b) == 0);

  // Extract 3 frames, tx can send remaining bytes in one frame.
  REQUIRE(link_recv(rxa, 3072) == 3072);
  REQUIRE(link_recv(rxb, 3072) == 3072);
  while (pump(t1, t2));
  REQUIRE(pn_delivery_pending(dta1) == 0);
  REQUIRE(pn_delivery_pending(dtb1) == 0);
  // Window should be 2 as seen by sender
  REQUIRE(pn_session_remote_incoming_window(s1a) == 2);
  REQUIRE(pn_session_remote_incoming_window(s1b) == 2);

  // Drain receivers.  "b" is below lwm so peer gets update.  Opposite for "a".
  int remaining = pn_delivery_pending(dra1);
  REQUIRE(link_recv(rxa, 5120) == remaining);
  remaining = pn_delivery_pending(drb1);
  REQUIRE(link_recv(rxb, 5120) == remaining);
  while (pump(t1, t2));
  REQUIRE(pn_session_remote_incoming_window(s1a) == 2);
  REQUIRE(pn_session_remote_incoming_window(s1b) == 4);

  // Send and consume one more frame.  Now "a" incoming_window drops below lwm but "b" does not.
  REQUIRE(link_send(txa, onefrm) == (ssize_t) onefrm);
  REQUIRE(link_send(txb, onefrm) == (ssize_t) onefrm);
  REQUIRE(xfer(t1,t2) > 0);
  REQUIRE(pn_session_remote_incoming_window(s1a) == 1);
  REQUIRE(pn_session_remote_incoming_window(s1b) == 3);
  remaining = pn_delivery_pending(dra1);
  REQUIRE(link_recv(rxa, 5120) == remaining);
  remaining = pn_delivery_pending(drb1);
  REQUIRE(link_recv(rxb, 5120) == remaining);
  while (pump(t1, t2));
  REQUIRE(pn_session_remote_incoming_window(s1a) == 4);
  REQUIRE(pn_session_remote_incoming_window(s1b) == 3);

  pn_transport_unbind(t1);
  pn_transport_free(t1);
  pn_connection_free(c1);

  pn_transport_unbind(t2);
  pn_transport_free(t2);
  pn_connection_free(c2);
}

TEST_CASE("max_frame") {
  const uint32_t amqp_min_max_frame_size = 512;
  pn_connection_t *c1 = pn_connection();
  pn_transport_t *t1 = pn_transport();
  pn_transport_bind(t1, c1);

  pn_connection_t *c2 = pn_connection();
  pn_transport_t *t2 = pn_transport();
  pn_transport_set_server(t2);

  // Can set to zero, i.e. no max frame
  pn_transport_set_max_frame(t2, 0);
  REQUIRE(pn_transport_get_max_frame(t2) == 0);
  // Restricted to AMQP minimum.
  pn_transport_set_max_frame(t2, 1);
  REQUIRE(pn_transport_get_max_frame(t2) == amqp_min_max_frame_size);
  // Otherwise OK
  pn_transport_set_max_frame(t2, amqp_min_max_frame_size + 1);
  REQUIRE(pn_transport_get_max_frame(t2) == amqp_min_max_frame_size + 1);
  pn_transport_set_max_frame(t2, UINT32_MAX);
  REQUIRE(pn_transport_get_max_frame(t2) == UINT32_MAX);

  // Can still change post bind
  pn_transport_bind(t2, c2);
  pn_transport_set_max_frame(t2, 4096);
  REQUIRE(pn_transport_get_max_frame(t2) == 4096);

  pn_connection_open(c1);
  pn_connection_open(c2);
  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }
  REQUIRE(pn_connection_state(c2) == (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));

  // No change allowed after peers have negotiated OPEN frame.
  pn_transport_set_max_frame(t2, 4097);  // Should be silently ignored.
  REQUIRE(pn_transport_get_max_frame(t2) == 4096);
  pn_transport_set_max_frame(t2, 0);     // Can't turn off either.
  REQUIRE(pn_transport_get_max_frame(t2) == 4096);

  pn_transport_unbind(t1);
  pn_transport_free(t1);
  pn_connection_free(c1);

  pn_transport_unbind(t2);
  pn_transport_free(t2);
  pn_connection_free(c2);
}

TEST_CASE("delivery_tag_limit") {
  // The spec allows 32 octets of delivery-tag. A stringified UUID is 36, a
  // common way for applications to overrun the limit.
  const char uuid_tag[] = "f81d4fae-7dec-11d0-a765-00a0c91e6bf6";
  REQUIRE(strlen(uuid_tag) == 36);

  pn_connection_t *c1 = pn_connection();
  pn_transport_t *t1 = pn_transport();
  pn_transport_bind(t1, c1);

  pn_connection_t *c2 = pn_connection();
  pn_transport_t *t2 = pn_transport();
  pn_transport_set_server(t2);
  pn_transport_bind(t2, c2);

  test_setup(c1, t1, c2, t2);

  pn_link_t *tx = pn_link_head(c1, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(tx);
  pn_link_t *rx = pn_link_head(c2, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(rx);
  pn_link_flow(rx, 10);

  // An over long outgoing tag is truncated to the maximum, keeping the leading octets.
  pn_delivery_t *d1 = pn_delivery(tx, pn_dtag(uuid_tag, 36));
  pn_delivery_tag_t sent = pn_delivery_tag(d1);
  REQUIRE(sent.size == 32);
  REQUIRE(memcmp(sent.start, uuid_tag, 32) == 0);

  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }
  REQUIRE(pn_delivery_writable(d1));
  pn_link_send(tx, "ABC", 4);
  pn_link_advance(tx);
  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }

  // The receiver sees the same truncated tag, i.e. what we report locally is what
  // actually went on the wire.
  pn_delivery_t *rd = pn_link_current(rx);
  REQUIRE(rd);
  pn_delivery_tag_t received = pn_delivery_tag(rd);
  REQUIRE(received.size == 32);
  REQUIRE(memcmp(received.start, uuid_tag, 32) == 0);
  pn_delivery_settle(rd);
  pn_delivery_settle(d1);

  // Truncation still applies once the one-shot warning for this link has fired.
  pn_delivery_t *d2 = pn_delivery(tx, pn_dtag(uuid_tag, 36));
  REQUIRE(pn_delivery_tag(d2).size == 32);
  pn_link_advance(tx);
  pn_delivery_settle(d2);

  // A tag exactly at the limit is left alone.
  pn_delivery_t *d3 = pn_delivery(tx, pn_dtag(uuid_tag, 32));
  REQUIRE(pn_delivery_tag(d3).size == 32);
  pn_link_advance(tx);
  pn_delivery_settle(d3);

  // As is a short one.
  pn_delivery_t *d4 = pn_delivery(tx, pn_dtag("tag-4", 6));
  REQUIRE(pn_delivery_tag(d4).size == 6);
  pn_link_advance(tx);
  pn_delivery_settle(d4);

  // Inbound tags are left alone: an over long tag from a peer is its spec violation
  // to report, not something to rewrite under the application.
  pn_delivery_t *d5 = pn_delivery(rx, pn_dtag(uuid_tag, 36));
  REQUIRE(pn_delivery_tag(d5).size == 36);

  // Binary tags truncate too. A fresh link so the one-shot warning fires again, and
  // octets 0x00-0x1f are all unprintable, so the quoted form used in that warning is
  // at its longest: 32 * strlen("\\xNN").
  char binary_tag[40];
  for (size_t i = 0; i < sizeof(binary_tag); i++) binary_tag[i] = (char)i;
  pn_link_t *tx2 = pn_sender(pn_session_head(c1, 0), "binary-tag-sender");
  REQUIRE(tx2);
  pn_delivery_t *d6 = pn_delivery(tx2, pn_dtag(binary_tag, sizeof(binary_tag)));
  pn_delivery_tag_t binary_sent = pn_delivery_tag(d6);
  REQUIRE(binary_sent.size == 32);
  REQUIRE(memcmp(binary_sent.start, binary_tag, 32) == 0);

  pn_transport_unbind(t1);
  pn_transport_free(t1);
  pn_connection_free(c1);

  pn_transport_unbind(t2);
  pn_transport_free(t2);
  pn_connection_free(c2);
}

TEST_CASE("remote_disposition_data") {
  // A peer decides how large the encoding of a disposition's outcome is: the
  // annotations of a modified outcome, like the description of a rejected
  // one, are not bounded by anything the library picks. Reading that outcome
  // back in its raw form must return the octets the peer sent, all of them.
  // The annotation value is on the heap so that nothing resembling it is in
  // reach of a read that runs off the end of a stack buffer.
  const std::string annotation(2048, 'x');

  pn_connection_t *c1 = pn_connection();
  pn_transport_t *t1 = pn_transport();
  pn_transport_bind(t1, c1);

  pn_connection_t *c2 = pn_connection();
  pn_transport_t *t2 = pn_transport();
  pn_transport_set_server(t2);
  pn_transport_bind(t2, c2);

  test_setup(c1, t1, c2, t2);

  pn_link_t *tx = pn_link_head(c1, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(tx);
  pn_link_t *rx = pn_link_head(c2, (PN_LOCAL_ACTIVE | PN_REMOTE_ACTIVE));
  REQUIRE(rx);
  pn_link_flow(rx, 1);

  pn_delivery_t *sd = pn_delivery(tx, pn_dtag("tag", 3));
  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }
  REQUIRE(pn_delivery_writable(sd));
  pn_link_send(tx, "ABC", 4);
  pn_link_advance(tx);
  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }

  // The receiver modifies the delivery, annotating it with more than fits in
  // the scratch buffer that pni_disposition_to_raw() encodes into.
  pn_delivery_t *rd = pn_link_current(rx);
  REQUIRE(rd);
  pn_data_t *annotations = pn_disposition_annotations(pn_delivery_local(rd));
  REQUIRE(annotations);
  pn_data_put_map(annotations);
  pn_data_enter(annotations);
  pn_data_put_symbol(annotations, pn_bytes("key"));
  pn_data_put_string(annotations, pn_bytes(annotation));
  pn_data_exit(annotations);
  pn_delivery_update(rd, PN_MODIFIED);
  pn_delivery_settle(rd);
  while (pump(t1, t2)) {
    process_endpoints(c1);
    process_endpoints(c2);
  }

  // What the sender sees. pn_disposition_data() is what the Ruby and Go
  // bindings expose as Disposition#data and Disposition.Data().
  REQUIRE(pn_delivery_remote_state(sd) == PN_MODIFIED);
  pn_data_t *raw = pn_disposition_data(pn_delivery_remote(sd));
  REQUIRE(raw);
  pn_data_rewind(raw);
  REQUIRE(pn_data_next(raw));
  REQUIRE(pn_data_type(raw) == PN_LIST);
  REQUIRE(pn_data_enter(raw));
  REQUIRE(pn_data_next(raw)); // failed
  REQUIRE(pn_data_next(raw)); // undeliverable
  REQUIRE(pn_data_next(raw));
  REQUIRE(pn_data_type(raw) == PN_MAP);
  REQUIRE(pn_data_enter(raw));
  REQUIRE(pn_data_next(raw));
  pn_bytes_t key = pn_data_get_symbol(raw);
  CHECK(std::string(key.start, key.size) == "key");
  REQUIRE(pn_data_next(raw));
  pn_bytes_t value = pn_data_get_string(raw);
  REQUIRE(value.size == annotation.size());
  CHECK(std::string(value.start, value.size) == annotation);

  pn_delivery_settle(sd);

  pn_transport_unbind(t1);
  pn_transport_free(t1);
  pn_connection_free(c1);

  pn_transport_unbind(t2);
  pn_transport_free(t2);
  pn_connection_free(c2);
}
