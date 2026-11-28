#pragma once
#include <functional>
#include <map>
#include <string>

// A small HTTP/1.1 server: one thread per connection, one request per
// connection (Connection: close). Enough for the AxeForge web UI on a LAN.
namespace http {

struct Request {
    std::string method, path, query, body;
    std::map<std::string, std::string> headers;  // names lower-cased
    std::string peer;                             // client IP
    std::string header(const std::string &name) const;
    std::string arg(const std::string &key) const;  // from the query string
};

struct Response {
    int status = 200;
    std::string type = "application/json";
    std::string body;
    std::map<std::string, std::string> headers;
};

using Handler = std::function<void(const Request &, Response &)>;

// Blocks: serves `h` on `port` until the process ends. False if it can't bind.
bool serve(int port, Handler h);

}
