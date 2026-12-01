// KLAP v2 over HTTP: the device side of the Tapo local protocol, as handlers on the shared
// esp_http_server (port 80, see web.h).
//
//   POST /app/handshake1          body local_seed(16)   -> remote_seed || SHA256(local||remote||auth)
//                                                          + Set-Cookie TP_SESSIONID=..;TIMEOUT=86400
//   POST /app/handshake2          body SHA256(remote||local||auth), cookie -> 200 / 403
//   POST /app/request?seq=<n>     body sig||ct, cookie  -> sig||ct of the JSON reply
//
// Unknown or expired sessions, bad signatures and replayed seqs get HTTP 403, which makes
// clients (the knob, python-kasa) re-handshake. Several sessions are kept so more than one
// controller can talk to the light at once. KLAP replies carry "Connection: close" and the
// socket is closed after each one, as before the move to esp_http_server.
// The session table is only touched from the httpd task, so it needs no lock.
#pragma once

#include <esp_http_server.h>

namespace tapo_server {

// Derives the auth hash from secrets.h and registers the /app/* handlers.
void begin(httpd_handle_t server);

}  // namespace tapo_server
