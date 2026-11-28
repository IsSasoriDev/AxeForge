#pragma once
#include <string>

#include "cJSON.h"

// Canaan's miner API (core_miner). On the Nano 3S the trusted UNIX socket
// /run/avalon_miner_api.sock takes every command, writes included; TCP :4028
// only reads. One JSON request per connection, the reply ends with a NUL.
namespace avalon {

// "unix:/run/avalon_miner_api.sock" or "tcp:127.0.0.1:4028"
void set_endpoint(const std::string &ep);

// {"command":cmd,"parameter":param}; the parsed reply, or nullptr when the miner
// didn't answer. The caller frees it with cJSON_Delete.
cJSON *call(const std::string &cmd, const std::string &param = "");

// "S"/"I" status of a write: true when the miner took it. `msg` gets its text.
bool ok(cJSON *reply, std::string *msg = nullptr);

// ascset|0,<what>  (workmode,set,1 / reboot,0 / ...)
bool ascset(const std::string &what, std::string *msg = nullptr);

}
