#include "avalon.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <mutex>

namespace avalon {

static std::string s_ep = "unix:/run/avalon_miner_api.sock";
static std::mutex s_lock;  // the API serves one connection at a time anyway

void set_endpoint(const std::string &ep) { s_ep = ep; }

static int connect_ep()
{
    int fd = -1;
    if (s_ep.rfind("unix:", 0) == 0) {
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        snprintf(a.sun_path, sizeof a.sun_path, "%s", s_ep.c_str() + 5);
        if (connect(fd, (sockaddr *) &a, sizeof a) != 0) {
            close(fd);
            return -1;
        }
    } else {
        std::string hp = s_ep.rfind("tcp:", 0) == 0 ? s_ep.substr(4) : s_ep;
        size_t c = hp.rfind(':');
        // a numeric IPv4 address only (no resolver: the binary links statically)
        std::string host = hp.substr(0, c), port = c == std::string::npos ? "4028" : hp.substr(c + 1);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t) atoi(port.c_str()));
        if (inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) return -1;
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0 && connect(fd, (sockaddr *) &a, sizeof a) != 0) {
            close(fd);
            fd = -1;
        }
    }
    if (fd >= 0) {
        timeval tv{3, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    }
    return fd;
}

cJSON *call(const std::string &cmd, const std::string &param)
{
    cJSON *rq = cJSON_CreateObject();
    cJSON_AddStringToObject(rq, "command", cmd.c_str());
    if (!param.empty()) cJSON_AddStringToObject(rq, "parameter", param.c_str());
    char *txt = cJSON_PrintUnformatted(rq);
    cJSON_Delete(rq);
    std::string out;
    {
        std::lock_guard<std::mutex> g(s_lock);
        int fd = connect_ep();
        if (fd < 0) {
            free(txt);
            return nullptr;
        }
        // the miner wants the whole request within 300 ms on :4028: one write
        send(fd, txt, strlen(txt), MSG_NOSIGNAL);
        char buf[8192];
        ssize_t n;
        while ((n = recv(fd, buf, sizeof buf, 0)) > 0) {
            out.append(buf, (size_t) n);
            if (out.size() > 512 * 1024) break;
            if (!out.empty() && out.back() == '\0') break;  // the reply ends with a NUL
        }
        close(fd);
    }
    free(txt);
    while (!out.empty() && out.back() == '\0') out.pop_back();
    return out.empty() ? nullptr : cJSON_Parse(out.c_str());
}

bool ok(cJSON *r, std::string *msg)
{
    cJSON *st = cJSON_GetArrayItem(cJSON_GetObjectItem(r, "STATUS"), 0);
    if (!st) st = cJSON_GetObjectItem(r, "STATUS");
    const char *code = cJSON_GetStringValue(cJSON_GetObjectItem(st, "STATUS"));
    const char *m = cJSON_GetStringValue(cJSON_GetObjectItem(st, "Msg"));
    if (msg) *msg = m ? m : (r ? "" : "The miner didn't answer");
    return code && (*code == 'S' || *code == 'I');
}

bool ascset(const std::string &what, std::string *msg)
{
    cJSON *r = call("ascset", "0," + what);
    bool good = ok(r, msg);
    cJSON_Delete(r);
    return good;
}

}
