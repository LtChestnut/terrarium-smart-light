#include "tapo_server.h"

#include <Arduino.h>
#include <esp_random.h>
#include <lwip/sockets.h>
#include <string.h>

#include <string>
#include <vector>

#include "config.h"
#include "klap.h"
#include "secrets.h"
#include "tapo_device.h"

namespace tapo_server {
namespace {

constexpr int kMaxSessions = 4;
constexpr size_t kMaxBody = 4096;
constexpr uint32_t kPendingTimeoutMs = 30 * 1000;  // handshake1 -> handshake2

struct Session {
  bool used = false;
  bool established = false;
  char cookie[33] = {};  // 32 hex chars
  uint8_t local[16];
  uint8_t remote[16];
  klap::Cipher cipher;
  int32_t lastSeq = 0;
  uint32_t createdMs = 0;
  uint32_t lastUseMs = 0;
};

Session s_sessions[kMaxSessions];
uint8_t s_auth[32];

bool expired(const Session &s, uint32_t now) {
  if (!s.used) return true;
  if (!s.established) return now - s.createdMs > kPendingTimeoutMs;
  return now - s.createdMs > TAPO_SESSION_TIMEOUT_S * 1000UL;
}

Session *find(const std::string &cookie) {
  const uint32_t now = millis();
  for (Session &s : s_sessions) {
    if (s.used && !expired(s, now) && cookie == s.cookie) return &s;
  }
  return nullptr;
}

Session &allocate() {
  const uint32_t now = millis();
  Session *victim = &s_sessions[0];
  for (Session &s : s_sessions) {
    if (expired(s, now)) {
      victim = &s;
      break;
    }
    if (now - s.lastUseMs > now - victim->lastUseMs) victim = &s;  // least recently used
  }
  *victim = Session{};
  victim->used = true;
  victim->createdMs = victim->lastUseMs = now;
  uint8_t r[16];
  esp_fill_random(r, sizeof(r));
  for (int i = 0; i < 16; ++i) snprintf(victim->cookie + 2 * i, 3, "%02X", r[i]);
  return *victim;
}

// The client's address, for the log.
void peer(httpd_req_t *req, char *out, size_t len) {
  out[0] = '\0';
  sockaddr_in6 addr = {};
  socklen_t n = sizeof(addr);
  if (getpeername(httpd_req_to_sockfd(req), reinterpret_cast<sockaddr *>(&addr), &n) != 0) return;
  if (addr.sin6_family == AF_INET) {
    inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(&addr)->sin_addr, out, len);
  } else {
    // IPv4-mapped IPv6 (::ffff:a.b.c.d): the last 4 bytes.
    inet_ntop(AF_INET, reinterpret_cast<const uint8_t *>(&addr.sin6_addr) + 12, out, len);
  }
}

// The TP_SESSIONID value from the Cookie header ("" if none).
std::string cookieOf(httpd_req_t *req) {
  const size_t len = httpd_req_get_hdr_value_len(req, "Cookie");
  if (!len || len > 512) return {};
  std::string hdr(len + 1, '\0');
  if (httpd_req_get_hdr_value_str(req, "Cookie", &hdr[0], hdr.size()) != ESP_OK) return {};
  hdr.resize(len);
  const size_t sid = hdr.find("TP_SESSIONID=");
  if (sid == std::string::npos) return {};
  const size_t end = hdr.find(';', sid);
  std::string v = hdr.substr(sid + 13, end == std::string::npos ? std::string::npos : end - sid - 13);
  while (!v.empty() && v.back() == ' ') v.pop_back();
  while (!v.empty() && v.front() == ' ') v.erase(0, 1);
  return v;
}

bool readBody(httpd_req_t *req, std::vector<uint8_t> &body) {
  if (req->content_len > kMaxBody) return false;
  body.resize(req->content_len);
  size_t got = 0;
  int timeouts = 0;
  while (got < body.size()) {
    const int n = httpd_req_recv(req, reinterpret_cast<char *>(body.data()) + got, body.size() - got);
    if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 2) continue;
    if (n <= 0) return false;
    got += n;
  }
  return true;
}

esp_err_t respond(httpd_req_t *req, int status, const uint8_t *body = nullptr, size_t len = 0,
                  const char *setCookie = nullptr) {
  httpd_resp_set_status(req, status == 200   ? HTTPD_200
                             : status == 403 ? "403 Forbidden"
                             : status == 404 ? HTTPD_404
                                             : HTTPD_400);
  httpd_resp_set_type(req, "application/octet-stream");
  if (setCookie) httpd_resp_set_hdr(req, "Set-Cookie", setCookie);
  httpd_resp_set_hdr(req, "Connection", "close");
  const esp_err_t err = httpd_resp_send(req, reinterpret_cast<const char *>(body), len);
  httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
  return err;
}

esp_err_t handshake1(httpd_req_t *req) {
  std::vector<uint8_t> body;
  if (!readBody(req, body) || body.size() != 16) return respond(req, 400);
  Session &s = allocate();
  memcpy(s.local, body.data(), 16);
  esp_fill_random(s.remote, 16);
  uint8_t out[48];
  memcpy(out, s.remote, 16);
  klap::handshake1Hash(s.local, s.remote, s_auth, out + 16);
  char cookie[80];
  snprintf(cookie, sizeof(cookie), "TP_SESSIONID=%s;TIMEOUT=%d", s.cookie, TAPO_SESSION_TIMEOUT_S);
  return respond(req, 200, out, sizeof(out), cookie);
}

esp_err_t handshake2(httpd_req_t *req) {
  std::vector<uint8_t> body;
  if (!readBody(req, body)) return respond(req, 400);
  Session *s = find(cookieOf(req));
  if (!s || s->established || body.size() != 32) return respond(req, 403);
  uint8_t expect[32];
  klap::handshake2Hash(s->local, s->remote, s_auth, expect);
  char ip[48];
  peer(req, ip, sizeof(ip));
  if (memcmp(expect, body.data(), 32) != 0) {
    // The client's credentials differ from ours (or it's not a KLAP client).
    Serial.printf("[tapo] %s: handshake2 rejected (credentials mismatch?)\n", ip);
    s->used = false;
    return respond(req, 403);
  }
  s->cipher.init(s->local, s->remote, s_auth);
  s->lastSeq = s->cipher.initialSeq();
  s->established = true;
  s->lastUseMs = millis();
  Serial.printf("[tapo] %s: session established\n", ip);
  return respond(req, 200);
}

esp_err_t request(httpd_req_t *req) {
  std::vector<uint8_t> body;
  if (!readBody(req, body)) return respond(req, 400);
  Session *s = find(cookieOf(req));
  if (!s || !s->established) return respond(req, 403);
  char query[64];
  char seqStr[16];
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
      httpd_query_key_value(query, "seq", seqStr, sizeof(seqStr)) != ESP_OK) {
    return respond(req, 400);
  }
  const int32_t seq = static_cast<int32_t>(strtol(seqStr, nullptr, 10));
  // Reject replays: seq must move forward (wrap-aware, like the device's int32 counter).
  if (static_cast<int32_t>(static_cast<uint32_t>(seq) - static_cast<uint32_t>(s->lastSeq)) <= 0) {
    return respond(req, 403);
  }
  std::string plain;
  if (!s->cipher.open(seq, body.data(), body.size(), plain)) return respond(req, 403);
  s->lastSeq = seq;
  s->lastUseMs = millis();

  const std::string reply = tapo_device::handle(plain.data(), plain.size());
  std::vector<uint8_t> out;
  s->cipher.seal(seq, reinterpret_cast<const uint8_t *>(reply.data()), reply.size(), out);
  return respond(req, 200, out.data(), out.size());
}

}  // namespace

void begin(httpd_handle_t server) {
  klap::authHash(TAPO_EMAIL, TAPO_PASSWORD, s_auth);
  static const httpd_uri_t kUris[] = {
      {"/app/handshake1", HTTP_POST, handshake1, nullptr},
      {"/app/handshake2", HTTP_POST, handshake2, nullptr},
      {"/app/request", HTTP_POST, request, nullptr},  // matched on the path; ?seq= is the query
  };
  for (const httpd_uri_t &u : kUris) httpd_register_uri_handler(server, &u);
}

}  // namespace tapo_server
