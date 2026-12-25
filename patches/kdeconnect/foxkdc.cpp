// foxkdc: a small KDE Connect (protocol 8) peer for recovery. File transfer only.
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Written from the behaviour of KDE Connect's LAN backend and share plugin.
// Commands on stdin:  accept | reject | unpair | send <path> | quit
// Events on stdout:   one per line, fields separated by tabs.
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <poll.h>
#include <sched.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "json.hpp"

namespace {
constexpr int kUdpPort = 1716, kFirstPort = 1716, kFirstFilePort = 1739, kLastPort = 1764;
constexpr size_t kMaxIdentity = 8192, kMaxPacket = 1 << 20, kMaxLinks = 4;

struct Options {
  std::string state = "/sdcard/Fox/kdeconnect";
  std::string downloads = "/sdcard/Download0";
  std::string name = "OrangeFox";
  std::string broadcast = "255.255.255.255";
  std::string iface;       // if set, every socket is bound to this interface
  bool sandbox = false;
} opt;

std::string my_id;
EVP_PKEY* my_key = nullptr;
X509* my_cert = nullptr;
SSL_CTX* tls = nullptr;
int tcp_port = 0;
std::mutex out_lock;
int log_left = 60;  // caps discovery messages in recovery.log

// Peer-supplied text must not be able to forge event lines.
std::string Clean(std::string s) {
  for (char& c : s)
    if (static_cast<unsigned char>(c) < 32 || c == 127) c = '_';
  return s;
}

void Event(std::initializer_list<std::string> fields) {
  std::lock_guard<std::mutex> lock(out_lock);
  bool first = true;
  for (const auto& f : fields) {
    printf("%s%s", first ? "" : "\t", Clean(f).c_str());
    first = false;
  }
  printf("\n");
  fflush(stdout);
}

void Log(const std::string& text) {
  if (log_left > 0 && log_left--) Event({"log", text});
}

long long NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

bool ValidId(const std::string& id) {
  if (id.size() < 32 || id.size() > 38) return false;
  return std::all_of(id.begin(), id.end(), [](unsigned char c) { return isalnum(c) || c == '_' || c == '-'; });
}

// ---- identity on disk ----
void MakeDirs(const std::string& path) {
  for (size_t at = path.find('/', 1);; at = path.find('/', at + 1)) {
    mkdir(path.substr(0, at).c_str(), 0700);
    if (at == std::string::npos) break;
  }
}

FILE* Create(const std::string& path) {
  const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
  return fd < 0 ? nullptr : fdopen(fd, "w");
}

std::string CommonName(X509* cert) {
  char cn[128] = {};
  X509_NAME_get_text_by_NID(X509_get_subject_name(cert), NID_commonName, cn, sizeof(cn));
  return cn;
}

bool LoadIdentity() {
  const std::string key_path = opt.state + "/private.pem", cert_path = opt.state + "/certificate.pem";
  if (FILE* k = fopen(key_path.c_str(), "r")) {
    my_key = PEM_read_PrivateKey(k, nullptr, nullptr, nullptr);
    fclose(k);
  }
  if (FILE* c = fopen(cert_path.c_str(), "r")) {
    my_cert = PEM_read_X509(c, nullptr, nullptr, nullptr);
    fclose(c);
  }
  if (my_key && my_cert && ValidId(CommonName(my_cert))) {
    my_id = CommonName(my_cert);
    return true;
  }

  unsigned char random[16];
  if (RAND_bytes(random, sizeof(random)) != 1) return false;
  char hex[33];
  for (int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", random[i]);
  my_id = hex;

  EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
  my_key = nullptr;
  const bool generated = ctx && EVP_PKEY_keygen_init(ctx) > 0 &&
                         EVP_PKEY_CTX_set_ec_paramgen_curve_nid(ctx, NID_X9_62_prime256v1) > 0 &&
                         EVP_PKEY_keygen(ctx, &my_key) > 0;
  EVP_PKEY_CTX_free(ctx);
  if (!generated) return false;

  my_cert = X509_new();
  X509_set_version(my_cert, 2);
  ASN1_INTEGER_set(X509_get_serialNumber(my_cert), 1);
  // Fixed dates: the recovery clock is often wrong.
  ASN1_TIME_set_string(X509_getm_notBefore(my_cert), "200101000000Z");
  ASN1_TIME_set_string(X509_getm_notAfter(my_cert), "491231235959Z");
  X509_NAME* name = X509_get_subject_name(my_cert);
  auto add = [name](const char* field, const char* value) {
    X509_NAME_add_entry_by_txt(name, field, MBSTRING_ASC, reinterpret_cast<const unsigned char*>(value), -1, -1, 0);
  };
  add("O", "KDE");
  add("OU", "KDE Connect");
  add("CN", my_id.c_str());
  X509_set_issuer_name(my_cert, name);
  X509_set_pubkey(my_cert, my_key);
  if (!X509_sign(my_cert, my_key, EVP_sha256())) return false;

  FILE* k = Create(key_path);
  FILE* c = Create(cert_path);
  const bool saved = k && c && PEM_write_PrivateKey(k, my_key, nullptr, nullptr, 0, nullptr, nullptr) &&
                     PEM_write_X509(c, my_cert);
  if (k) fclose(k);
  if (c) fclose(c);
  return saved;
}

std::string TrustPath(const std::string& id) { return opt.state + "/trusted/" + id + ".pem"; }

X509* TrustedCert(const std::string& id) {
  FILE* f = fopen(TrustPath(id).c_str(), "r");
  if (!f) return nullptr;
  X509* cert = PEM_read_X509(f, nullptr, nullptr, nullptr);
  fclose(f);
  return cert;
}

// A paired device must present the certificate it paired with.
bool CertAllowed(const std::string& id, X509* presented) {
  if (!presented || CommonName(presented) != id) return false;
  if (access(TrustPath(id).c_str(), F_OK)) return true;  // not paired yet
  X509* pinned = TrustedCert(id);
  const bool same = pinned && X509_cmp(pinned, presented) == 0;
  X509_free(pinned);
  return same;
}

// ---- sockets and TLS ----
void Timeouts(int fd, int seconds) {
  timeval tv{seconds, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  const int on = 1;
  setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
}

bool BindIface(int fd) {
  return opt.iface.empty() ||
         !setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, opt.iface.c_str(), opt.iface.size() + 1);
}

int Connect(in_addr ip, int port) {
  const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return -1;
  if (!BindIface(fd)) {
    close(fd);
    return -1;
  }
  Timeouts(fd, 5);
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_addr = ip;
  to.sin_port = htons(port);
  if (syscall(__NR_connect, fd, reinterpret_cast<sockaddr*>(&to), sizeof(to))) {
    close(fd);
    return -1;
  }
  return fd;
}

int Listen(int first, int last, int& port) {
  for (port = first; port <= last; port++) {
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(port);
    if (BindIface(fd) && !bind(fd, reinterpret_cast<sockaddr*>(&at), sizeof(at)) && !listen(fd, 8)) return fd;
    close(fd);
  }
  return -1;
}

struct Stream {
  int fd = -1;
  SSL* ssl = nullptr;
  ~Stream() {
    if (ssl) SSL_free(ssl);
    if (fd >= 0) close(fd);
  }
  bool Handshake(bool server) {
    ssl = SSL_new(tls);
    if (!ssl) return false;
    SSL_clear_mode(ssl, SSL_MODE_AUTO_RETRY);
    SSL_set_fd(ssl, fd);
    return (server ? SSL_accept(ssl) : SSL_connect(ssl)) == 1;
  }
  X509* PeerCert() const { return SSL_get_peer_certificate(ssl); }  // caller frees
  bool Write(const void* data, size_t size) {
    const char* p = static_cast<const char*>(data);
    while (size) {
      const int n = SSL_write(ssl, p, static_cast<int>(std::min<size_t>(size, 16384)));
      if (n <= 0) return false;
      p += n;
      size -= n;
    }
    return true;
  }
  bool Write(const std::string& s) { return Write(s.data(), s.size()); }
};

// Reads one line of plain (pre-TLS) data without consuming anything after it.
bool PlainLine(int fd, std::string& line) {
  char c;
  while (line.size() < kMaxIdentity) {
    if (recv(fd, &c, 1, 0) != 1) return false;
    if (c == '\n') return true;
    line += c;
  }
  return false;
}

std::string Packet(const std::string& type, const std::string& body, const std::string& extra = "") {
  return "{\"id\":" + std::to_string(NowMs()) + ",\"type\":" + json::Quote(type) + ",\"body\":{" + body + "}" +
         extra + "}\n";
}

std::string IdentityBody(const std::string& more) {
  return "\"deviceId\":" + json::Quote(my_id) + ",\"deviceName\":" + json::Quote(opt.name) +
         ",\"protocolVersion\":8" + more;
}

std::string FullIdentity() {
  return Packet("kdeconnect.identity",
                IdentityBody(",\"deviceType\":\"phone\","
                             "\"incomingCapabilities\":[\"kdeconnect.share.request\"],"
                             "\"outgoingCapabilities\":[\"kdeconnect.share.request\"]"));
}

bool ParsePacket(const std::string& line, json::Value& v, const char* type = nullptr) {
  return json::Parser(line).Parse(v) && v["type"].type == json::Value::kString && (!type || v["type"].str() == type);
}

// ---- receiving files (one worker, in the order they were announced) ----
struct Incoming {
  in_addr ip;
  int port;
  long long size;
  std::string name, device;
};
std::mutex queue_lock;
std::condition_variable queue_ready;
std::deque<Incoming> queue_;
std::atomic<bool> stopping{false};

std::string SafeName(std::string name) {
  name = name.substr(name.find_last_of('/') + 1);
  name = Clean(name);
  if (name.empty() || name == "." || name == "..") name = "file";
  if (name.size() > 200) name = name.substr(name.size() - 200);
  return name;
}

// Never overwrites: "a.zip" becomes "a (1).zip".
std::string Publish(const std::string& part, const std::string& name) {
  const size_t dot = name.find_last_of('.');
  const std::string stem = dot && dot != std::string::npos ? name.substr(0, dot) : name;
  const std::string ext = dot && dot != std::string::npos ? name.substr(dot) : "";
  for (int i = 0; i < 1000; i++) {
    const std::string to = opt.downloads + "/" + (i ? stem + " (" + std::to_string(i) + ")" + ext : name);
    struct stat st;
    if (!lstat(to.c_str(), &st)) continue;
    // rename, because FUSE storage has no hard links
    return rename(part.c_str(), to.c_str()) ? "" : to;
  }
  return "";
}

bool Download(const Incoming& in) {
  Stream s;
  s.fd = Connect(in.ip, in.port);
  if (s.fd < 0) return false;
  // The sender only starts the handshake when it is this file's turn.
  Timeouts(s.fd, 180);  // ride out a Wi-Fi stall
  if (!s.Handshake(false)) return false;
  X509* peer = s.PeerCert();
  X509* pinned = TrustedCert(in.device);
  const bool ok = peer && pinned && !X509_cmp(peer, pinned);
  X509_free(peer);
  X509_free(pinned);
  if (!ok) return false;

  MakeDirs(opt.downloads);
  std::string part = opt.downloads + "/.foxkdc-XXXXXX";
  const int fd = mkstemp(&part[0]);
  if (fd < 0) return false;
  std::vector<char> buffer(1 << 16);
  long long done = 0;
  int shown = -1;
  bool good = true;
  while (good && !stopping && (in.size < 0 || done < in.size)) {
    const int n = SSL_read(s.ssl, buffer.data(), buffer.size());
    if (n <= 0) {
      const int error = SSL_get_error(s.ssl, n);
      if (error == SSL_ERROR_WANT_READ && !(errno == EAGAIN || errno == EWOULDBLOCK)) continue;
      good = in.size < 0 && error == SSL_ERROR_ZERO_RETURN;
      break;
    }
    if (in.size >= 0 && done + n > in.size) good = false;
    else good = write(fd, buffer.data(), n) == n;
    done += n;
    const int percent = in.size > 0 ? static_cast<int>(done * 100 / in.size) : 0;
    if (percent != shown) Event({"receiving", in.name, std::to_string(shown = percent)});
  }
  if (close(fd)) good = false;
  if (stopping || (in.size >= 0 && done != in.size)) good = false;
  std::string path;
  if (good) path = Publish(part, in.name);
  if (path.empty()) {
    unlink(part.c_str());
    return false;
  }
  Event({"received", path});
  return true;
}

void Downloader() {
  for (;;) {
    Incoming next;
    {
      std::unique_lock<std::mutex> lock(queue_lock);
      queue_ready.wait(lock, [] { return stopping || !queue_.empty(); });
      if (stopping) return;
      next = queue_.front();
      queue_.pop_front();
    }
    if (!Download(next)) Event({"error", "receive failed: " + next.name});
  }
}

// ---- links to devices ----
struct Link {
  Stream stream;
  std::string id, name, buffer;
  in_addr ip{};
  bool paired = false, asking = false, requested = false, dead = false;
  long long asked_at = 0, timestamp = 0;
};
std::vector<std::unique_ptr<Link>> links;

std::string PublicKey(X509* cert) {
  EVP_PKEY* key = X509_get_pubkey(cert);
  unsigned char* der = nullptr;
  const int n = i2d_PUBKEY(key, &der);
  std::string out;
  if (n > 0) out.assign(reinterpret_cast<char*>(der), n);
  OPENSSL_free(der);
  EVP_PKEY_free(key);
  return out;
}

// The code both screens show while pairing.
std::string VerificationKey(X509* peer, long long timestamp) {
  std::string a = PublicKey(my_cert), b = PublicKey(peer);
  if (a < b) std::swap(a, b);
  const std::string all = a + b + std::to_string(timestamp);
  unsigned char hash[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const unsigned char*>(all.data()), all.size(), hash);
  char out[9];
  snprintf(out, sizeof(out), "%02X%02X%02X%02X", hash[0], hash[1], hash[2], hash[3]);
  return out;
}

void SendPair(Link& l, bool pair) {
  if (!l.stream.Write(Packet("kdeconnect.pair", pair ? "\"pair\":true" : "\"pair\":false"))) l.dead = true;
}

// Pins the peer's certificate and marks the link paired.
bool Trust(Link& l) {
  MakeDirs(opt.state + "/trusted");
  X509* cert = l.stream.PeerCert();
  FILE* f = Create(TrustPath(l.id));
  const bool saved = f && cert && PEM_write_X509(f, cert);
  if (f) fclose(f);
  X509_free(cert);
  if (!saved) {
    Event({"error", "could not save pairing"});
    return false;
  }
  l.paired = true;
  return true;
}

void AddLink(std::unique_ptr<Link> link) {
  Stream& s = link->stream;
  X509* cert = s.PeerCert();
  const bool allowed = CertAllowed(link->id, cert);
  X509_free(cert);
  if (!allowed) {
    Event({"error", "certificate does not match, refused: " + link->id});
    return;
  }
  if (!s.Write(FullIdentity())) return;
  // Their full identity, sent over TLS.
  std::string line;
  char c;
  const long long deadline = NowMs() + 3000;
  while (line.size() < kMaxIdentity && NowMs() < deadline) {
    const int n = SSL_read(s.ssl, &c, 1);
    if (n == 1) {
      if (c == '\n') break;
      line += c;
    } else if (SSL_get_error(s.ssl, n) != SSL_ERROR_WANT_READ) {
      return;
    }
  }
  json::Value v;
  if (!ParsePacket(line, v, "kdeconnect.identity") || v["body"]["deviceId"].str() != link->id ||
      v["body"]["protocolVersion"].num() != 8)
    return;
  link->name = v["body"]["deviceName"].str().substr(0, 32);
  link->paired = !access(TrustPath(link->id).c_str(), F_OK);
  // Peers reconnect whenever they hear an announcement. A pairing that is waiting
  // for an answer belongs to the device, so it moves to the new link.
  for (auto& old : links)
    if (old->id == link->id) {
      link->asking = old->asking;
      link->requested = old->requested;
      link->asked_at = old->asked_at;
      link->timestamp = old->timestamp;
      old->dead = true;
    }
  links.erase(std::remove_if(links.begin(), links.end(), [](const auto& l) { return l->dead; }), links.end());
  if (links.size() >= kMaxLinks) return;
  Event({"device", link->id, link->paired ? "paired" : "new", link->name});
  links.push_back(std::move(link));
}

void HandlePacket(Link& l, const std::string& line) {
  json::Value v;
  if (!ParsePacket(line, v)) return;
  const std::string type = v["type"].str();
  const json::Value& body = v["body"];
  if (type == "kdeconnect.pair") {
    if (!body["pair"].truth()) {
      if (l.paired) unlink(TrustPath(l.id).c_str());
      l.paired = l.asking = l.requested = false;
      Event({"unpaired", l.id});
      return;
    }
    if (l.requested) {  // they accepted our request
      l.requested = false;
      if (Trust(l)) Event({"paired", l.id, l.name});
      return;
    }
    const long long timestamp = body["timestamp"].num(-1);
    if (timestamp < 0) {  // an answer to a request we no longer have
      if (!l.paired) SendPair(l, false);  // so both sides agree: not paired
      return;
    }
    if (l.paired) {             // they forgot us: ask the user again
      unlink(TrustPath(l.id).c_str());
      l.paired = false;
    }
    // The clock skew limit is not applied: recovery time is unreliable, and
    // the user compares the code before accepting.
    l.asking = true;
    l.asked_at = NowMs();
    l.timestamp = timestamp;
    X509* cert = l.stream.PeerCert();
    Event({"pair-request", l.id, VerificationKey(cert, timestamp), l.name});
    X509_free(cert);
  } else if (type == "kdeconnect.share.request") {
    if (!l.paired) {
      // The sender believes it is paired. Say otherwise instead of dropping silently.
      if (!l.asking && !l.requested) SendPair(l, false);
      Event({"error", "file refused, pair " + l.name + " first"});
      return;
    }
    if (body["filename"].type != json::Value::kString) {
      Event({"error", "only files are supported"});
      return;
    }
    const std::string name = SafeName(body["filename"].str());
    const long long size = v["payloadSize"].num(0);
    const long long port = v["payloadTransferInfo"]["port"].num(0);
    if (size == 0) {  // an empty file has no payload connection
      MakeDirs(opt.downloads);
      std::string part = opt.downloads + "/.foxkdc-XXXXXX";
      const int fd = mkstemp(&part[0]);
      if (fd >= 0) close(fd);
      const std::string path = fd >= 0 ? Publish(part, name) : "";
      if (!path.empty()) Event({"received", path});
      return;
    }
    if (port < 1024 || port > 65535) return;
    std::lock_guard<std::mutex> lock(queue_lock);
    if (queue_.size() >= 10000) return;
    queue_.push_back({l.ip, static_cast<int>(port), size, name, l.id});
    queue_ready.notify_one();
  }
}

void ReadLink(Link& l) {
  char data[4096];
  do {
    const int n = SSL_read(l.stream.ssl, data, sizeof(data));
    if (n <= 0) {
      if (SSL_get_error(l.stream.ssl, n) != SSL_ERROR_WANT_READ) l.dead = true;
      break;
    }
    l.buffer.append(data, n);
    size_t end;
    while ((end = l.buffer.find('\n')) != std::string::npos) {
      HandlePacket(l, l.buffer.substr(0, end));
      l.buffer.erase(0, end + 1);
    }
    if (l.buffer.size() > kMaxPacket) l.dead = true;
  } while (!l.dead && SSL_pending(l.stream.ssl) > 0);
}

// They connected to us: they introduce themselves in plain text, we are the TLS client.
void AcceptLink(int server) {
  sockaddr_in from{};
  socklen_t size = sizeof(from);
  auto link = std::make_unique<Link>();
  link->stream.fd = syscall(__NR_accept4, server, reinterpret_cast<sockaddr*>(&from), &size, SOCK_CLOEXEC);
  if (link->stream.fd < 0) return;
  Timeouts(link->stream.fd, 2);
  link->ip = from.sin_addr;
  std::string line;
  json::Value v;
  if (!PlainLine(link->stream.fd, line) || !ParsePacket(line, v, "kdeconnect.identity")) return;
  link->id = v["body"]["deviceId"].str();
  if (!ValidId(link->id) || link->id == my_id || v["body"]["protocolVersion"].num() != 8 ||
      (!v["body"]["targetDeviceId"].str().empty() && v["body"]["targetDeviceId"].str() != my_id)) {
    Log("refused a connection: unexpected identity");
    return;
  }
  if (!link->stream.Handshake(false)) return Log("TLS failed on an incoming connection");
  AddLink(std::move(link));
}

// We heard their broadcast: we connect to them and are the TLS server.
void Discovered(int udp) {
  char data[kMaxIdentity];
  sockaddr_in from{};
  socklen_t size = sizeof(from);
  const ssize_t n = recvfrom(udp, data, sizeof(data), MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&from), &size);
  if (n <= 0) return;
  json::Value v;
  if (!ParsePacket(std::string(data, n), v, "kdeconnect.identity")) return;
  const std::string id = v["body"]["deviceId"].str();
  const long long port = v["body"]["tcpPort"].num(0);
  if (!ValidId(id) || id == my_id || v["body"]["protocolVersion"].num() != 8 || port < kFirstPort || port > kLastPort)
    return;
  for (const auto& l : links)
    if (l->id == id) return;
  auto link = std::make_unique<Link>();
  link->id = id;
  link->ip = from.sin_addr;
  link->stream.fd = Connect(from.sin_addr, static_cast<int>(port));
  const std::string who = inet_ntoa(from.sin_addr);
  if (link->stream.fd < 0) return Log("heard " + who + " but cannot connect back");
  Timeouts(link->stream.fd, 2);
  const std::string hello = Packet("kdeconnect.identity", IdentityBody(",\"targetDeviceId\":" + json::Quote(id) +
                                                                       ",\"targetProtocolVersion\":8"));
  if (send(link->stream.fd, hello.data(), hello.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(hello.size())) return;
  if (!link->stream.Handshake(true)) return Log("TLS failed with " + who);
  AddLink(std::move(link));
}

// The default gateway of the interface. On a phone's or tablet's hotspot this is
// the hotspot device itself.
bool Gateway(in_addr& out) {
  FILE* f = fopen("/proc/net/route", "r");
  if (!f) return false;
  char line[256], name[32];
  unsigned dest, via;
  bool found = false;
  while (!found && fgets(line, sizeof(line), f))
    found = sscanf(line, "%31s %x %x", name, &dest, &via) == 3 && opt.iface == name && !dest && via;
  fclose(f);
  if (found) out.s_addr = via;  // already in network byte order
  return found;
}

// Announces to everyone, to this subnet, and directly to the gateway: many
// hotspots and routers drop the plain broadcast.
void Broadcast(int udp) {
  const std::string hello =
      Packet("kdeconnect.identity", IdentityBody(",\"deviceType\":\"phone\",\"tcpPort\":" + std::to_string(tcp_port)));
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(kUdpPort);
  auto send_to = [&](in_addr ip) {
    to.sin_addr = ip;
    const bool sent = sendto(udp, hello.data(), hello.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to)) >= 0;
    const int error = errno;
    static int reported = 0;
    if (reported < 6 && ++reported)
      Log("announce to " + std::string(inet_ntoa(ip)) + (sent ? " sent" : std::string(" failed: ") + strerror(error)));
  };
  in_addr ip{};
  if (inet_pton(AF_INET, opt.broadcast.c_str(), &ip) != 1) return;
  send_to(ip);
  if (opt.iface.empty()) return;
  ifreq request{};
  snprintf(request.ifr_name, sizeof(request.ifr_name), "%s", opt.iface.c_str());
  if (!ioctl(udp, SIOCGIFBRDADDR, &request))
    send_to(reinterpret_cast<sockaddr_in*>(&request.ifr_broadaddr)->sin_addr);
  if (Gateway(ip)) send_to(ip);
}

// ---- sending one file ----
std::atomic<bool> sending{false};

void Upload(int server, int fd, long long size, std::string name, std::string device) {
  bool good = false;
  pollfd wait{server, POLLIN, 0};
  if (poll(&wait, 1, 30000) == 1) {
    Stream s;
    s.fd = syscall(__NR_accept4, server, nullptr, nullptr, SOCK_CLOEXEC);
    if (s.fd >= 0) {
      Timeouts(s.fd, 180);
      if (s.Handshake(true)) {
        X509* peer = s.PeerCert();
        X509* pinned = TrustedCert(device);
        good = peer && pinned && !X509_cmp(peer, pinned);
        X509_free(peer);
        X509_free(pinned);
        std::vector<char> buffer(1 << 16);
        long long done = 0;
        int shown = -1;
        while (good && done < size && !stopping) {
          const ssize_t n = read(fd, buffer.data(), std::min<long long>(buffer.size(), size - done));
          good = n > 0 && s.Write(buffer.data(), n);
          done += n > 0 ? n : 0;
          const int percent = static_cast<int>(done * 100 / size);
          if (good && percent != shown) Event({"sending", name, std::to_string(shown = percent)});
        }
        good = good && done == size;
        SSL_shutdown(s.ssl);
      }
    }
  }
  close(server);
  close(fd);
  if (good) Event({"sent", name});
  else Event({"error", "send failed: " + name});
  sending = false;
}

void Send(const std::string& path, int fd) {  // fd < 0: open the path ourselves
  Link* to = nullptr;
  for (auto& l : links)
    if (l->paired && !l->dead) to = l.get();
  if (!to || sending) {
    if (fd >= 0) close(fd);
    return Event({"error", to ? "already sending a file" : "no paired device connected"});
  }
  if (fd < 0) fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  struct stat st {};
  if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0) {
    if (fd >= 0) close(fd);
    return Event({"error", "cannot send (missing, empty or not a file): " + path});
  }
  int port = 0;
  const int server = Listen(kFirstFilePort, kLastPort, port);
  if (server < 0) {
    close(fd);
    return Event({"error", "no free port"});
  }
  const std::string name = path.substr(path.find_last_of('/') + 1);
  const std::string size = std::to_string(static_cast<long long>(st.st_size));
  const std::string packet =
      Packet("kdeconnect.share.request",
             "\"filename\":" + json::Quote(name) + ",\"lastModified\":" +
                 std::to_string(static_cast<long long>(st.st_mtime) * 1000) +
                 ",\"numberOfFiles\":1,\"totalPayloadSize\":" + size,
             ",\"payloadSize\":" + size + ",\"payloadTransferInfo\":{\"port\":" + std::to_string(port) + "}");
  if (!to->stream.Write(packet)) {
    to->dead = true;
    close(server);
    close(fd);
    return Event({"error", "connection lost"});
  }
  sending = true;
  std::thread(Upload, server, fd, static_cast<long long>(st.st_size), name, to->id).detach();
}

std::deque<int> passed;  // descriptors received with "sendfd" commands

bool find_now = false;

void Command(const std::string& line) {
  if (line == "quit") {
    stopping = true;
  } else if (line.compare(0, 5, "send ") == 0) {
    Send(line.substr(5), -1);
  } else if (line.compare(0, 7, "sendfd ") == 0) {
    if (passed.empty()) return Event({"error", "no file was passed"});
    const int fd = passed.front();
    passed.pop_front();
    Send(line.substr(7), fd);
  } else if (line == "accept" || line == "reject") {
    for (auto& l : links) {
      if (!l->asking) continue;
      l->asking = false;
      if (line == "reject") {
        SendPair(*l, false);
        continue;
      }
      if (!Trust(*l)) continue;
      SendPair(*l, true);
      Event({"paired", l->id, l->name});
    }
  } else if (line == "find") {
    find_now = true;
  } else if (line == "cancel") {
    for (auto& l : links) {
      if (!l->requested) continue;
      l->requested = false;
      SendPair(*l, false);
    }
  } else if (line == "pair" || line.compare(0, 5, "pair ") == 0) {
    const std::string want = line.size() > 5 ? line.substr(5) : "";
    for (auto& l : links) {
      if (!want.empty() && l->id != want) continue;
      if (l->paired || l->asking || l->requested || l->dead) continue;
      l->timestamp = NowMs() / 1000;  // seconds; peers refuse a clock over 30 min off
      if (!l->stream.Write(Packet("kdeconnect.pair", "\"pair\":true,\"timestamp\":" + std::to_string(l->timestamp)))) {
        l->dead = true;
        continue;
      }
      l->requested = true;
      l->asked_at = NowMs();
      X509* cert = l->stream.PeerCert();
      Event({"pairing", l->id, VerificationKey(cert, l->timestamp), l->name});
      X509_free(cert);
      break;
    }
  } else if (line == "unpair" || line.compare(0, 7, "unpair ") == 0) {
    const std::string want = line.size() > 7 ? line.substr(7) : "";
    for (auto& l : links) {
      if (!l->paired || (!want.empty() && l->id != want)) continue;
      unlink(TrustPath(l->id).c_str());
      l->paired = false;
      SendPair(*l, false);
      Event({"unpaired", l->id});
    }
  }
}

int AcceptAnyCert(int, X509_STORE_CTX*) { return 1; }  // identity is checked by pinning

// Reads commands. On a socket, files to send arrive as SCM_RIGHTS descriptors,
// so this process never needs permission to open them.
ssize_t ReadInput(char* data, size_t size) {
  iovec io{data, size};
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * 4)];
  msghdr msg{};
  msg.msg_iov = &io;
  msg.msg_iovlen = 1;
  msg.msg_control = control;
  msg.msg_controllen = sizeof(control);
  const ssize_t n = recvmsg(0, &msg, MSG_CMSG_CLOEXEC);
  if (n < 0 && errno == ENOTSOCK) return read(0, data, size);
  for (cmsghdr* c = n > 0 ? CMSG_FIRSTHDR(&msg) : nullptr; c; c = CMSG_NXTHDR(&msg, c)) {
    if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
    for (size_t i = 0; i < (c->cmsg_len - CMSG_LEN(0)) / sizeof(int); i++) {
      int fd;
      memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof(int));
      passed.push_back(fd);
    }
  }
  return n;
}

// Refuses what a file transfer never needs: running programs, tracing, mounts,
// namespaces, modules, and any socket that is not IPv4.
bool Sandbox() {
#if defined(__aarch64__)
  const unsigned arch = AUDIT_ARCH_AARCH64;
#elif defined(__x86_64__)
  const unsigned arch = AUDIT_ARCH_X86_64;
#else
  return false;
#endif
  std::vector<sock_filter> f;
  auto add = [&f](unsigned short code, unsigned k, unsigned char jt = 0, unsigned char jf = 0) {
    f.push_back({code, jt, jf, k});
  };
  const unsigned deny = SECCOMP_RET_ERRNO | EPERM;
  add(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch));
  add(BPF_JMP | BPF_JEQ | BPF_K, arch, 1, 0);
  add(BPF_RET | BPF_K, SECCOMP_RET_KILL);
  add(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr));
#if defined(__x86_64__)
  add(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1);  // x32 calls
  add(BPF_RET | BPF_K, deny);
#endif
  const long blocked[] = {
      __NR_execve, __NR_execveat, __NR_ptrace, __NR_process_vm_readv, __NR_process_vm_writev,
      __NR_mount, __NR_umount2, __NR_pivot_root, __NR_chroot, __NR_unshare, __NR_setns,
      __NR_bpf, __NR_perf_event_open, __NR_keyctl, __NR_add_key, __NR_request_key,
      __NR_init_module, __NR_finit_module, __NR_delete_module, __NR_kexec_load, __NR_reboot,
      __NR_swapon, __NR_swapoff, __NR_open_by_handle_at, __NR_userfaultfd,
#ifdef __NR_io_uring_setup
      __NR_io_uring_setup,
#endif
  };
  for (long nr : blocked) {
    add(BPF_JMP | BPF_JEQ | BPF_K, static_cast<unsigned>(nr), 0, 1);
    add(BPF_RET | BPF_K, deny);
  }
#ifdef __NR_clone3
  add(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone3, 0, 1);
  add(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS);  // libc falls back to clone
#endif
  add(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone, 0, 4);
  add(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0]));
  add(BPF_JMP | BPF_JSET | BPF_K,
      CLONE_NEWNS | CLONE_NEWUSER | CLONE_NEWNET | CLONE_NEWPID | CLONE_NEWIPC | CLONE_NEWUTS, 0, 1);
  add(BPF_RET | BPF_K, deny);
  add(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
  add(BPF_JMP | BPF_JEQ | BPF_K, __NR_socket, 0, 3);
  add(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0]));
  add(BPF_JMP | BPF_JEQ | BPF_K, AF_INET, 1, 0);
  add(BPF_RET | BPF_K, deny);
  add(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
  sock_fprog program{static_cast<unsigned short>(f.size()), f.data()};
  return !prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) && !prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program);
}

int Run() {
  signal(SIGPIPE, SIG_IGN);
  umask(022);
  if (opt.sandbox && !Sandbox()) {
    Event({"error", "cannot install the sandbox"});
    return 1;
  }
  MakeDirs(opt.state + "/trusted");
  if (!LoadIdentity()) {
    Event({"error", "cannot create identity in " + opt.state});
    return 1;
  }
  tls = SSL_CTX_new(TLS_method());
  SSL_CTX_set_min_proto_version(tls, TLS1_2_VERSION);
  SSL_CTX_set_verify(tls, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, AcceptAnyCert);
  if (SSL_CTX_use_certificate(tls, my_cert) != 1 || SSL_CTX_use_PrivateKey(tls, my_key) != 1) return 1;

  const int server = Listen(kFirstPort, kLastPort, tcp_port);
  const int udp = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  const int on = 1;
  setsockopt(udp, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
  setsockopt(udp, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
  sockaddr_in at{};
  at.sin_family = AF_INET;
  at.sin_port = htons(kUdpPort);
  if (server < 0 || !BindIface(udp) || bind(udp, reinterpret_cast<sockaddr*>(&at), sizeof(at))) {
    Event({"error", "network ports are busy"});
    return 1;
  }
  Event({"ready", my_id, std::to_string(tcp_port)});
  std::thread downloader(Downloader);
  std::string input;
  long long next_broadcast = 0;
  while (!stopping) {
    if (find_now || NowMs() >= next_broadcast) {
      find_now = false;
      Broadcast(udp);
      next_broadcast = NowMs() + (links.empty() ? 5000 : 30000);
    }
    std::vector<pollfd> fds = {{0, POLLIN, 0}, {server, POLLIN, 0}, {udp, POLLIN, 0}};
    const size_t count = links.size();
    for (size_t i = 0; i < count; i++) fds.push_back({links[i]->stream.fd, POLLIN, 0});
    if (poll(fds.data(), fds.size(), 500) < 0) continue;
    for (size_t i = 0; i < count; i++)
      if (fds[3 + i].revents) ReadLink(*links[i]);
    if (fds[0].revents) {
      char data[512];
      const ssize_t n = ReadInput(data, sizeof(data));
      if (n <= 0) break;  // the GUI went away
      input.append(data, n);
      size_t end;
      while ((end = input.find('\n')) != std::string::npos) {
        Command(input.substr(0, end));
        input.erase(0, end + 1);
      }
    }
    for (auto& l : links) {
      if ((l->asking || l->requested) && NowMs() - l->asked_at > 30000) {
        l->asking = l->requested = false;
        SendPair(*l, false);
        Event({"error", "pairing timed out"});
      }
      if (l->dead) Event({"gone", l->id});
    }
    links.erase(std::remove_if(links.begin(), links.end(), [](const auto& l) { return l->dead; }), links.end());
    if (fds[1].revents) AcceptLink(server);
    if (fds[2].revents) Discovered(udp);
  }
  stopping = true;
  queue_ready.notify_all();
  downloader.join();
  for (int i = 0; sending && i < 350; i++) usleep(100000);
  return 0;
}
}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; i++) {
    const std::string flag = argv[i];
    if (flag == "--sandbox") {
      opt.sandbox = true;
      continue;
    }
    if (i + 1 >= argc) break;
    if (flag == "--state") opt.state = argv[i + 1];
    else if (flag == "--downloads") opt.downloads = argv[i + 1];
    else if (flag == "--name") opt.name = argv[i + 1];
    else if (flag == "--broadcast") opt.broadcast = argv[i + 1];
    else if (flag == "--iface") opt.iface = argv[i + 1];
    i++;
  }
  return Run();
}
