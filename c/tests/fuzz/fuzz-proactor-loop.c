/* Fuzzer: drive the epoll proactor (c/src/proactor/, ~5.5k lines absent from
 * every coverage report) over an in-process loopback connection.
 *
 * Threat model: untrusted input = the whole fuzz buffer, played by a local
 * POSIX socket as the remote AMQP peer of a pn_proactor_connect2 client.
 * Exercises proactor event loop, timer, connect/read/write/disconnect paths
 * and AMQP client-side frame handling over real sockets. Bounding: one
 * proactor, one connection, <=30 rounds, 50 ms timeout backstop, fuzz bytes
 * fed in bounded chunks from a non-blocking peer socket; OS-assigned port.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <proton/connection.h>
#include <proton/delivery.h>
#include <proton/event.h>
#include <proton/link.h>
#include <proton/proactor.h>
#include <proton/session.h>
#include <proton/transport.h>

#include "libFuzzingEngine.h"

#define MAX_ROUNDS 30
#define ROUND_TIMEOUT_MS 50
#define CHUNK_MAX 512
#define READ_DISCARD_MAX 65536

static int set_nonblocking(int fd) {
  int fl = fcntl(fd, F_GETFL, 0);
  return (fl < 0) ? -1 : fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

int LLVMFuzzerTestOneInput(const uint8_t *Data, size_t Size) {
  int lfd = socket(AF_INET, SOCK_STREAM, 0);
  if (lfd < 0) return 0;
  int reuse = 1;
  setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
  sa.sin_family = AF_INET;
  sa.sin_port = htons(0);
  sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(lfd, 4) != 0) {
    close(lfd);
    return 0;
  }
  socklen_t slen = sizeof(sa);
  getsockname(lfd, (struct sockaddr *)&sa, &slen);
  int port = ntohs(sa.sin_port);

  char addr[64];
  snprintf(addr, sizeof(addr), "127.0.0.1:%d", port);

  pn_proactor_t *p = pn_proactor();
  pn_proactor_set_timeout(p, ROUND_TIMEOUT_MS);

  pn_connection_t *conn = pn_connection();
  pn_proactor_connect2(p, conn, NULL, addr);

  int pfd = -1, finished = 0, round = 0;
  size_t pos = 0;
  while (!finished && round < MAX_ROUNDS) {
    pn_event_batch_t *batch = pn_proactor_wait(p);
    pn_event_t *e;
    while ((e = pn_event_batch_next(batch)) != NULL) {
      switch (pn_event_type(e)) {
      case PN_CONNECTION_INIT: {
        pn_connection_t *c = pn_event_connection(e);
        pn_connection_set_container(c, "fuzz-proactor-client");
        pn_connection_open(c);
        pn_session_t *s = pn_session(c);
        pn_session_open(s);
        pn_link_t *snd = pn_sender(s, "fz-snd");
        pn_terminus_set_address(pn_link_target(snd), "fz-target");
        pn_link_open(snd);
        pn_link_t *rcv = pn_receiver(s, "fz-rcv");
        pn_terminus_set_address(pn_link_source(rcv), "fz-source");
        pn_link_open(rcv);
        pn_link_flow(rcv, 32);
      } break;
      case PN_SESSION_REMOTE_OPEN:
        pn_session_open(pn_event_session(e));
        break;
      case PN_LINK_REMOTE_OPEN: {
        pn_link_t *l = pn_event_link(e);
        pn_link_open(l);
        pn_link_flow(l, 32);
      } break;
      case PN_DELIVERY: {
        pn_delivery_t *d = pn_event_delivery(e);
        if (pn_delivery_readable(d) && !pn_delivery_partial(d)) {
          static char rbuf[READ_DISCARD_MAX];
          (void)pn_link_recv(pn_delivery_link(d), rbuf, READ_DISCARD_MAX);
          pn_delivery_update(d, PN_ACCEPTED);
          pn_delivery_settle(d);
        }
      } break;
      case PN_CONNECTION_REMOTE_CLOSE:
      case PN_TRANSPORT_ERROR:
        pn_connection_close(pn_event_connection(e));
        break;
      case PN_PROACTOR_TIMEOUT:
        /* re-arm: waits must never block without an armed timeout */
        if (round >= MAX_ROUNDS / 2) {
          pn_proactor_disconnect(p, NULL);
          finished = 1;
        } else {
          pn_proactor_set_timeout(p, ROUND_TIMEOUT_MS);
        }
        break;
      case PN_PROACTOR_INACTIVE:
        finished = 1;
        break;
      default:
        break;
      }
    }
    pn_proactor_done(p, batch);
    round++;

    struct pollfd pf = {lfd, POLLIN, 0};
    if (pfd < 0 && poll(&pf, 1, 0) == 1) {
      pfd = accept(lfd, NULL, NULL);
      if (pfd >= 0) set_nonblocking(pfd);
    }
    if (pfd >= 0) {
      if (pos < Size) {
        size_t n = Size - pos;
        if (n > CHUNK_MAX) n = CHUNK_MAX;
        ssize_t w = send(pfd, Data + pos, n, MSG_DONTWAIT);
        if (w > 0) pos += (size_t)w;
      } else {
        shutdown(pfd, SHUT_WR);
      }
      static char discard[8192];
      while (recv(pfd, discard, sizeof(discard), MSG_DONTWAIT) > 0) {
      }
    }
  }

  pn_proactor_disconnect(p, NULL);
  for (int i = 0; i < 20 && !finished; i++) {
    pn_proactor_set_timeout(p, ROUND_TIMEOUT_MS);
    pn_event_batch_t *batch = pn_proactor_wait(p);
    for (pn_event_t *e = pn_event_batch_next(batch); e != NULL;
         e = pn_event_batch_next(batch)) {
      if (pn_event_type(e) == PN_PROACTOR_INACTIVE) finished = 1;
    }
    pn_proactor_done(p, batch);
  }
  pn_proactor_free(p);
  if (pfd >= 0) close(pfd);
  close(lfd);
  return 0;
}
