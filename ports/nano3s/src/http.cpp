#include "http.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <thread>

namespace http {

static const size_t MAX_HEAD = 16 * 1024;
static const size_t MAX_BODY = 512 * 1024;  // a firmware upload is not taken here

std::string Request::header(const std::string &name) const
{
    auto it = headers.find(name);
    return it == headers.end() ? "" : it->second;
}

static std::string unescape(const std::string &s)
{
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '+') o += ' ';
        else if (s[i] == '%' && i + 2 < s.size()) {
            o += (char) strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else o += s[i];
    }
    return o;
}

std::string Request::arg(const std::string &key) const
{
    size_t p = 0;
    while (p < query.size()) {
        size_t amp = query.find('&', p);
        std::string kv = query.substr(p, amp == std::string::npos ? std::string::npos : amp - p);
        size_t eq = kv.find('=');
        if (unescape(kv.substr(0, eq)) == key) return eq == std::string::npos ? "" : unescape(kv.substr(eq + 1));
        if (amp == std::string::npos) break;
        p = amp + 1;
    }
    return "";
}

static const char *reason(int s)
{
    switch (s) {
    case 200: return "OK";
    case 204: return "No Content";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 413: return "Payload Too Large";
    default: return s >= 500 ? "Internal Server Error" : "Error";
    }
}

static bool send_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w <= 0) return false;
        p += w;
        n -= (size_t) w;
    }
    return true;
}

static void reply(int fd, const Response &r)
{
    std::string h = "HTTP/1.1 " + std::to_string(r.status) + " " + reason(r.status) + "\r\n";
    h += "Content-Type: " + r.type + "\r\n";
    h += "Content-Length: " + std::to_string(r.body.size()) + "\r\n";
    h += "Connection: close\r\nCache-Control: no-store\r\n";
    for (auto &kv : r.headers) h += kv.first + ": " + kv.second + "\r\n";
    h += "\r\n";
    if (send_all(fd, h.data(), h.size())) send_all(fd, r.body.data(), r.body.size());
}

static void client(int fd, std::string peer, Handler h)
{
    timeval tv{10, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    std::string buf;
    char tmp[4096];
    size_t head_end;
    while ((head_end = buf.find("\r\n\r\n")) == std::string::npos) {
        ssize_t n = recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0 || buf.size() > MAX_HEAD) {
            close(fd);
            return;
        }
        buf.append(tmp, (size_t) n);
    }
    Request q;
    q.peer = peer;
    std::string head = buf.substr(0, head_end);
    size_t eol = head.find("\r\n");
    std::string line = head.substr(0, eol);
    size_t s1 = line.find(' '), s2 = line.find(' ', s1 + 1);
    if (s1 == std::string::npos || s2 == std::string::npos) {
        close(fd);
        return;
    }
    q.method = line.substr(0, s1);
    std::string target = line.substr(s1 + 1, s2 - s1 - 1);
    size_t qm = target.find('?');
    q.path = target.substr(0, qm);
    if (qm != std::string::npos) q.query = target.substr(qm + 1);
    size_t p = eol == std::string::npos ? head.size() : eol + 2;
    while (p < head.size()) {
        size_t e = head.find("\r\n", p);
        std::string hl = head.substr(p, e == std::string::npos ? std::string::npos : e - p);
        size_t c = hl.find(':');
        if (c != std::string::npos) {
            std::string k = hl.substr(0, c), v = hl.substr(c + 1);
            std::transform(k.begin(), k.end(), k.begin(), ::tolower);
            v.erase(0, v.find_first_not_of(" \t"));
            q.headers[k] = v;
        }
        if (e == std::string::npos) break;
        p = e + 2;
    }
    size_t len = strtoul(q.header("content-length").c_str(), nullptr, 10);
    Response r;
    if (len > MAX_BODY) {
        r.status = 413;
        r.type = "text/plain";
        r.body = "Too large";
        reply(fd, r);
        close(fd);
        return;
    }
    q.body = buf.substr(head_end + 4);
    while (q.body.size() < len) {
        ssize_t n = recv(fd, tmp, sizeof tmp, 0);
        if (n <= 0) break;
        q.body.append(tmp, (size_t) n);
    }
    q.body.resize(std::min(q.body.size(), len));
    try {
        h(q, r);
    } catch (...) {
        r.status = 500;
        r.type = "text/plain";
        r.body = "Internal error";
    }
    reply(fd, r);
    shutdown(fd, SHUT_WR);
    close(fd);
}

bool serve(int port, Handler h)
{
    int s = socket(AF_INET6, SOCK_STREAM, 0);
    bool v6 = s >= 0;
    if (!v6) s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return false;
    int one = 1, zero = 0;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    int rc;
    if (v6) {
        setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof zero);  // IPv4 too
        sockaddr_in6 a{};
        a.sin6_family = AF_INET6;
        a.sin6_addr = in6addr_any;
        a.sin6_port = htons((uint16_t) port);
        rc = bind(s, (sockaddr *) &a, sizeof a);
    } else {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = INADDR_ANY;
        a.sin_port = htons((uint16_t) port);
        rc = bind(s, (sockaddr *) &a, sizeof a);
    }
    if (rc != 0 || listen(s, 16) != 0) {
        close(s);
        return false;
    }
    while (true) {
        sockaddr_storage ss{};
        socklen_t sl = sizeof ss;
        int fd = accept(s, (sockaddr *) &ss, &sl);
        if (fd < 0) continue;
        char ip[64] = "";
        if (ss.ss_family == AF_INET6) {
            auto *a = (sockaddr_in6 *) &ss;
            inet_ntop(AF_INET6, &a->sin6_addr, ip, sizeof ip);
            if (!strncmp(ip, "::ffff:", 7)) memmove(ip, ip + 7, strlen(ip + 7) + 1);
        } else {
            inet_ntop(AF_INET, &((sockaddr_in *) &ss)->sin_addr, ip, sizeof ip);
        }
        std::thread(client, fd, std::string(ip), h).detach();
    }
}

}
