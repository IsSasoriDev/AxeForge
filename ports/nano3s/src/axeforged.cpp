// AxeForge for the Avalon Nano 3S.
//
// The Nano 3S runs Linux on a Canaan K230. Canaan's own processes keep doing
// what they do well and what needs the hardware: mm_miner (power rail, fans,
// watchdog), asic_miner (the A3197S chips) and core_miner (stratum and the
// miner API). This daemon replaces their web server (miner_web): it serves the
// AxeForge web UI, maps the miner's state onto AxeForge's API, and adds the
// AxeForge features that sit above the chips: work modes from the Tuning page,
// quiet hours, the History, Discord/Telegram alerts and the hour/day charts.
// Everything it changes goes through core_miner's trusted API socket, the same
// way Canaan's web server does it.
//
//   axeforged [--port 80] [--api unix:/run/avalon_miner_api.sock]
//             [--share /usr/share/axeforge] [--data /data/userconfig]

#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <deque>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "avalon.h"
#include "cJSON.h"
#include "http.h"

#define AXEFORGE_NANO_VERSION "1.5.1-nano3s.1"

static std::string g_share = "/usr/share/axeforge";
static std::string g_data = "/data/userconfig";
static std::string g_log = "/data/userdata/log/miner.log";
static int g_port = 80;
static std::mutex g_mx;       // guards everything below
static time_t g_started = time(nullptr);

// ------------------------------------------------------------------ files
static std::string read_file(const std::string &p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return "";
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static bool write_file(const std::string &p, const std::string &d)
{
    std::string tmp = p + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << d;
    }
    return rename(tmp.c_str(), p.c_str()) == 0;  // whole file or the old one, never half
}

static cJSON *skeleton(const char *name)
{
    std::string t = read_file(g_share + "/skeleton/" + name + ".json");
    cJSON *j = cJSON_Parse(t.c_str());
    return j ? j : cJSON_CreateObject();
}

static std::string print(cJSON *j)
{
    char *t = cJSON_PrintUnformatted(j);
    std::string s = t ? t : "{}";
    free(t);
    return s;
}

static void set_num(cJSON *o, const char *k, double v)
{
    if (!o) return;
    if (std::isnan(v) || std::isinf(v)) v = 0;
    cJSON *x = cJSON_GetObjectItem(o, k);
    if (x) cJSON_ReplaceItemInObject(o, k, cJSON_CreateNumber(v));
    else cJSON_AddNumberToObject(o, k, v);
}

static void set_str(cJSON *o, const char *k, const std::string &v)
{
    if (!o) return;
    if (cJSON_GetObjectItem(o, k)) cJSON_ReplaceItemInObject(o, k, cJSON_CreateString(v.c_str()));
    else cJSON_AddStringToObject(o, k, v.c_str());
}

static void set_bool(cJSON *o, const char *k, bool v)
{
    if (!o) return;
    if (cJSON_GetObjectItem(o, k)) cJSON_ReplaceItemInObject(o, k, cJSON_CreateBool(v));
    else cJSON_AddBoolToObject(o, k, v);
}

static double num(cJSON *o, const char *k, double def = 0)
{
    cJSON *v = cJSON_GetObjectItem(o, k);
    if (cJSON_IsNumber(v)) return v->valuedouble;
    if (cJSON_IsString(v)) return atof(v->valuestring);
    return def;
}

static std::string str(cJSON *o, const char *k)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(o, k));
    return s ? s : "";
}

// ------------------------------------------------------------------ settings
// The ESP32 settings form, as a JSON file on /data (it survives Canaan's OTA).
// Secrets are kept, never sent back: the UI gets "<name>Set" flags instead.
static cJSON *g_cfg = nullptr;
static const char *SECRETS[] = {"discord", "tgtoken", "mqttpass", "priceurl", "solarurl", "wpass"};

static void cfg_load()
{
    g_cfg = skeleton("settings");
    cJSON *saved = cJSON_Parse(read_file(g_data + "/axeforge.json").c_str());
    if (saved)
        for (cJSON *it = saved->child; it; it = it->next)
            if (it->string) {
                cJSON_DeleteItemFromObject(g_cfg, it->string);
                cJSON_AddItemToObject(g_cfg, it->string, cJSON_Duplicate(it, 1));
            }
    cJSON_Delete(saved);
    if (!cJSON_GetObjectItem(g_cfg, "workmode")) cJSON_AddNumberToObject(g_cfg, "workmode", 1);
}

static void cfg_save() { write_file(g_data + "/axeforge.json", print(g_cfg)); }

static cJSON *cfg_public()
{
    cJSON *c = cJSON_Duplicate(g_cfg, 1);
    for (const char *k : SECRETS) {
        bool set = !str(c, k).empty();
        cJSON_DeleteItemFromObject(c, k);
        set_bool(c, (std::string(k == std::string("discord") ? "discord" : k == std::string("tgtoken") ? "tg" : k) + "Set").c_str(), set);
    }
    return c;
}

// ------------------------------------------------------------------ live state
struct Point {
    float ghs, temp, power;
};
static cJSON *g_summary = nullptr, *g_estats = nullptr, *g_pools = nullptr, *g_coin = nullptr, *g_version = nullptr;
static bool g_online = false;            // the miner API answered the last poll
static std::deque<Point> g_hour;         // every 30 s, the last hour
static std::deque<Point> g_day;          // every 5 min, the last 24 h
static double g_best = 0;                // all-time best share (persisted)
static int g_blocks = 0;

static cJSON *mm(cJSON *estats, const char *block)
{
    cJSON *st = cJSON_GetArrayItem(cJSON_GetObjectItem(estats, "STATS"), 0);
    cJSON *s = cJSON_GetObjectItem(st, "MMID0Summary");
    return block ? cJSON_GetObjectItem(s, block) : s;
}

static cJSON *summary0() { return cJSON_GetArrayItem(cJSON_GetObjectItem(g_summary, "SUMMARY"), 0); }

static double hashrate_ghs()
{
    double g = num(mm(g_estats, "Hashinfo"), "GHSspd", -1);
    if (g < 0) g = num(summary0(), "MHS 1m") / 1000.0;
    return g;
}

static double power_w()
{
    cJSON *ps = cJSON_GetObjectItem(mm(g_estats, "Sysinfo"), "PS");
    cJSON *w = cJSON_GetArrayItem(ps, 6);  // PS[6]: the supply's output power, W
    return cJSON_IsNumber(w) ? w->valuedouble : 0;
}

// ------------------------------------------------------------------ History
// The same entries as the ESP32 History: how each boot came about, faults,
// restarts, work mode changes. Kept on /data, the newest 24.
static cJSON *g_inc = nullptr;

static void inc_add(const char *kind, const std::string &text)
{
    cJSON *e = cJSON_CreateObject();
    cJSON_AddNumberToObject(e, "t", (double) time(nullptr));
    cJSON_AddNumberToObject(e, "up", (double) (time(nullptr) - g_started));
    cJSON_AddStringToObject(e, "kind", kind);
    cJSON_AddStringToObject(e, "text", text.c_str());
    cJSON_InsertItemInArray(g_inc, 0, e);
    while (cJSON_GetArraySize(g_inc) > 24) cJSON_DeleteItemFromArray(g_inc, 24);
    write_file(g_data + "/axeforge-history.json", print(g_inc));
    fprintf(stderr, "history: %s: %s\n", kind, text.c_str());
}

// Canaan's reboot reasons (BOOTBY 0xRR.SSSSSSSS), as MINER.md lists them
static std::string boot_reason(const std::string &bootby)
{
    unsigned r = (unsigned) strtoul(bootby.c_str(), nullptr, 16);
    switch (r) {
    case 0x01: return "Power on (the supply was off or unplugged)";
    case 0x02: return "Restart from the web page";
    case 0x03: return "Restart over the API";
    case 0x04: return "Hung: the miner's watchdog restarted it";
    case 0x06: return "System restart (crash or stop)";
    case 0x07: return "Restart: lost contact with the chips";
    case 0x08: return "Restart: no pool for too long";
    case 0x09: return "Factory reset";
    case 0x0C: return "Restart: power error";
    case 0x0D: return "Restart after a firmware update";
    case 0x11: return "Restart: no shares";
    case 0x12: return "Restart: hashrate too low";
    case 0x13: return "Restart: hashrate lost";
    default: return "Restart (reason " + bootby + ")";
    }
}

// ------------------------------------------------------------------ notifications
// Discord and Telegram through curl, when the image has it (Canaan's has).
static void sh_quote(std::string &o, const std::string &s)
{
    o += '\'';
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    o += '\'';
}

// The caller holds g_mx; the sending happens on a thread of its own.
static void notify(const std::string &text)
{
    const std::string discord = str(g_cfg, "discord"), tok = str(g_cfg, "tgtoken"), chat = str(g_cfg, "tgchat");
    if (discord.empty() && tok.empty()) return;
    std::string host = "Avalon Nano 3S";
    std::string msg = "**" + host + "**: " + text;
    std::thread([=] {
        if (!discord.empty()) {
            cJSON *b = cJSON_CreateObject();
            cJSON_AddStringToObject(b, "content", msg.c_str());
            std::string cmd = "curl -s -m 15 -H 'Content-Type: application/json' -d ";
            sh_quote(cmd, print(b));
            cJSON_Delete(b);
            cmd += ' ';
            sh_quote(cmd, discord);
            cmd += " >/dev/null 2>&1";
            if (system(cmd.c_str()) != 0) fprintf(stderr, "notify: Discord failed\n");
        }
        if (!tok.empty() && !chat.empty()) {
            std::string cmd = "curl -s -m 15 --data-urlencode ";
            sh_quote(cmd, "text=" + text);
            cmd += " --data-urlencode ";
            sh_quote(cmd, "chat_id=" + chat);
            cmd += ' ';
            sh_quote(cmd, "https://api.telegram.org/bot" + tok + "/sendMessage");
            cmd += " >/dev/null 2>&1";
            if (system(cmd.c_str()) != 0) fprintf(stderr, "notify: Telegram failed\n");
        }
    }).detach();
}

// ------------------------------------------------------------------ quiet hours
// The Nano's own lever is its work mode (0 eco, 1 standard, 2 super): quiet
// hours run eco, then put back the mode set on the Tuning page.
static bool in_window(int h, int from, int to)
{
    if (from == to) return false;
    return from < to ? h >= from && h < to : h >= from || h < to;
}

static int running_mode()
{
    return (int) num(mm(g_estats, "Hashinfo"), "WORKMODE", num(mm(g_estats, "Sysinfo"), "WORKMODE", -1));
}

static const char *mode_name(int m) { return m == 0 ? "eco" : m == 1 ? "standard" : m == 2 ? "super" : "--"; }

// The caller holds g_mx (for the History entry).
static bool apply_mode(int want, const char *why)
{
    std::string msg;
    if (avalon::ascset("workmode,set," + std::to_string(want), &msg)) {
        inc_add("pause", std::string(why) + ": work mode " + mode_name(want));
        return true;
    }
    fprintf(stderr, "workmode %d refused: %s\n", want, msg.c_str());
    return false;
}

// ------------------------------------------------------------------ poller
static void poll_loop()
{
    int tick = 0;
    bool was_mining = false, quiet_now = false;
    long known_boot = atol(read_file(g_data + "/axeforge-boot").c_str());  // the miner's start, unix time
    double day_sum[3] = {0, 0, 0};
    int day_n = 0;
    while (true) {
        cJSON *su = avalon::call("summary"), *es = avalon::call("estats"), *po = avalon::call("pools");
        cJSON *co = tick % 12 == 0 ? avalon::call("coin") : nullptr;
        cJSON *ve = !g_version ? avalon::call("version") : nullptr;
        std::lock_guard<std::mutex> g(g_mx);
        g_online = su && es;
        if (su) cJSON_Delete(g_summary), g_summary = su;
        if (es) cJSON_Delete(g_estats), g_estats = es;
        if (po) cJSON_Delete(g_pools), g_pools = po;
        if (co) cJSON_Delete(g_coin), g_coin = co;
        if (ve) g_version = ve;

        if (g_online) {
            // a new boot of the miner: its start time moved. Once per boot, with
            // the reason Canaan's supervisor recorded (BOOTBY "0xRR.SSSSSSSS").
            const long boot = (long) time(nullptr) - (long) num(summary0(), "Elapsed");
            if (labs(boot - known_boot) > 120) {
                known_boot = boot;
                write_file(g_data + "/axeforge-boot", std::to_string(boot));
                std::string bb = str(mm(g_estats, "Sysinfo"), "BOOTBY");
                inc_add("boot", bb.size() >= 4 ? boot_reason(bb.substr(2, 2)) : "Started");
            }
            const double ghs = hashrate_ghs(), temp = num(mm(g_estats, "Hashinfo"), "TMax"), w = power_w();
            if (tick % 6 == 0) {  // 30 s
                g_hour.push_back({(float) ghs, (float) temp, (float) w});
                if (g_hour.size() > 120) g_hour.pop_front();
            }
            day_sum[0] += ghs, day_sum[1] += temp, day_sum[2] += w, day_n++;
            if (tick % 60 == 59) {  // 5 min
                g_day.push_back({(float) (day_sum[0] / day_n), (float) (day_sum[1] / day_n), (float) (day_sum[2] / day_n)});
                if (g_day.size() > 288) g_day.pop_front();
                day_sum[0] = day_sum[1] = day_sum[2] = 0;
                day_n = 0;
            }
            // events
            const bool mining = ghs > 1;
            if (was_mining && !mining) {
                inc_add("fault", "Hashing stopped");
                notify("hashing stopped");
            } else if (!was_mining && mining && tick > 2) {
                inc_add("fault", "Hashing again");
            }
            was_mining = mining;
            const double best = num(summary0(), "Best Share");
            if (best > g_best) {
                if (g_best > 0) notify("new best share: " + std::to_string((long long) best));
                g_best = best;
                write_file(g_data + "/axeforge-best", std::to_string(g_best));
            }
            const int blocks = (int) num(summary0(), "Found Blocks");
            if (blocks > g_blocks) {
                notify("BLOCK FOUND!");
                inc_add("fault", "Block found!");
                g_blocks = blocks;
            }
            // quiet hours
            time_t now = time(nullptr);
            struct tm lt;
            localtime_r(&now, &lt);
            const bool want_quiet = cJSON_IsTrue(cJSON_GetObjectItem(g_cfg, "quieton")) &&
                                    in_window(lt.tm_hour, (int) num(g_cfg, "quietfrom"), (int) num(g_cfg, "quietto"));
            const int user_mode = (int) num(g_cfg, "workmode", 1);
            const int want = want_quiet ? 0 : user_mode;
            // on a change, and every 30 s while the miner runs another mode (a
            // refused or lost request, or a change from the Nano's own app)
            if (want_quiet != quiet_now || (tick % 6 == 0 && running_mode() >= 0 && running_mode() != want)) {
                const char *why = want_quiet ? "Quiet hours" : quiet_now ? "Quiet hours over" : "Work mode";
                quiet_now = want_quiet;
                if (running_mode() != want) apply_mode(want, why);
            }
        }
        tick++;
        g_mx.unlock();
        sleep(5);
        g_mx.lock();  // the lock_guard releases it
    }
}

// ------------------------------------------------------------------ API: status
static std::string ip_of_miner()
{
    std::string out;
    FILE *p = popen("ip -4 -o addr show scope global 2>/dev/null | awk '{print $4}' | cut -d/ -f1 | head -1", "r");
    if (p) {
        char b[64] = "";
        if (fgets(b, sizeof b, p)) out = b;
        pclose(p);
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
    return out;
}

static std::string host_name()
{
    char h[64] = "";
    gethostname(h, sizeof h);
    return h;
}

static cJSON *status_json()
{
    cJSON *r = skeleton("status");
    cJSON *si = mm(g_estats, "Sysinfo"), *hi = mm(g_estats, "Hashinfo"), *s0 = summary0();
    const double ghs = hashrate_ghs();
    set_str(r, "platform", "nano3s");
    set_str(r, "status", !g_online ? "Connecting" : ghs > 1 ? "Mining" : "Connecting");
    set_num(r, "hashrate", ghs);
    set_num(r, "expected", num(hi, "GHSmm"));
    set_num(r, "errorPct", num(s0, "Device Hardware%"));
    set_num(r, "chipTemp", num(hi, "TMax"));
    set_num(r, "vrTemp", num(si, "OTemp"));
    set_bool(r, "vrSensor", true);
    set_bool(r, "tempOk", g_online);
    set_str(r, "board", "Avalon Nano 3S");
    set_str(r, "asicModel", str(hi, "Core").empty() ? "A3197S" : str(hi, "Core"));
    set_num(r, "asicCount", num(hi, "TA", 1));
    set_num(r, "chipsDetected", num(hi, "TA", 1));
    // no per-chip cards: Canaan's estats only lists them with "all", and the
    // dashboard's hashrate, temperature and error rate already cover the board
    cJSON_DeleteItemFromObject(r, "chips");
    cJSON_AddArrayToObject(r, "chips");
    set_bool(r, "overclocked", false);
    set_num(r, "power", power_w());
    cJSON *ps = cJSON_GetObjectItem(si, "PS");
    set_num(r, "vout", cJSON_GetArrayItem(ps, 2) ? cJSON_GetArrayItem(ps, 2)->valuedouble / 1000.0 : 0);
    set_num(r, "iout", cJSON_GetArrayItem(ps, 3) ? cJSON_GetArrayItem(ps, 3)->valuedouble : 0);
    set_num(r, "coreMv", cJSON_GetArrayItem(ps, 5) ? cJSON_GetArrayItem(ps, 5)->valuedouble : 0);
    set_num(r, "freq", num(hi, "Freq"));
    set_num(r, "fanPct", num(si, "FanR"));
    cJSON *fans = cJSON_GetObjectItem(r, "fans");
    if (fans) {
        while (cJSON_GetArraySize(fans) > 1) cJSON_DeleteItemFromArray(fans, 1);
        cJSON *f = cJSON_GetArrayItem(fans, 0);
        set_str(f, "label", "Fan");
        set_bool(f, "connected", true);
        set_num(f, "speedPerc", num(si, "FanR"));
    }
    set_num(r, "fanCount", 1);
    set_num(r, "uptime", num(s0, "Elapsed"));
    set_str(r, "resetReason", str(si, "BOOTBY"));
    set_str(r, "ip", ip_of_miner());
    set_str(r, "hostname", host_name());
    set_str(r, "version", AXEFORGE_NANO_VERSION);
    set_str(r, "screen", "nano");
    // pools
    cJSON *pl = cJSON_GetObjectItem(g_pools, "POOLS");
    cJSON *act = nullptr;
    for (cJSON *p = pl ? pl->child : nullptr; p; p = p->next)
        if (cJSON_IsTrue(cJSON_GetObjectItem(p, "Stratum Active"))) act = p;
    cJSON *pool = cJSON_GetObjectItem(r, "pool");
    set_bool(pool, "connected", act != nullptr);
    set_str(pool, "host", act ? str(act, "URL") : "");
    set_num(pool, "diff", act ? num(act, "Diff", num(act, "Last Share Difficulty")) : 0);
    set_num(pool, "accepted", num(s0, "Accepted"));
    set_num(pool, "rejected", num(s0, "Rejected"));
    set_num(pool, "bestDiff", g_best);
    set_num(pool, "sessionBest", num(s0, "Best Share"));
    set_num(pool, "networkDiff", num(cJSON_GetArrayItem(cJSON_GetObjectItem(g_coin, "COIN"), 0), "Network Difficulty"));
    set_num(pool, "blocks", g_blocks);
    set_str(pool, "mode", "failover");
    cJSON *pools = cJSON_GetObjectItem(r, "pools");
    if (pools) {
        cJSON *shape = cJSON_Duplicate(cJSON_GetArrayItem(pools, 0), 1);
        while (cJSON_GetArraySize(pools)) cJSON_DeleteItemFromArray(pools, 0);
        int i = 0;
        for (cJSON *p = pl ? pl->child : nullptr; p && shape && i < 3; p = p->next, i++) {
            cJSON *o = cJSON_Duplicate(shape, 1);
            std::string url = str(p, "URL");
            set_bool(o, "enabled", !url.empty() && str(p, "Status") != "Disabled");
            set_bool(o, "connected", cJSON_IsTrue(cJSON_GetObjectItem(p, "Stratum Active")));
            set_str(o, "host", url);
            set_num(o, "diff", num(p, "Diff", num(p, "Last Share Difficulty")));
            set_num(o, "accepted", num(p, "Accepted"));
            set_num(o, "rejected", num(p, "Rejected"));
            set_num(o, "best", num(p, "Best Share"));
            set_num(o, "workPct", cJSON_IsTrue(cJSON_GetObjectItem(p, "Stratum Active")) ? 100 : 0);
            set_str(o, "status", str(p, "Status"));
            cJSON_AddItemToArray(pools, o);
        }
        cJSON_Delete(shape);
    }
    // tuner card: the work mode
    cJSON *tu = cJSON_GetObjectItem(r, "tuner");
    const int m = running_mode();
    set_str(tu, "note", std::string("Work mode: ") + mode_name(m));
    set_num(r, "workmode", m);
    // charts on the dashboard read the history arrays here
    cJSON *wd = cJSON_GetObjectItem(r, "watchdog");
    set_str(wd, "last", "");
    return r;
}

static cJSON *series_json(const std::deque<Point> &d, int step)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "step", step);
    cJSON *h = cJSON_AddArrayToObject(r, "hashrate"), *t = cJSON_AddArrayToObject(r, "temp"),
          *p = cJSON_AddArrayToObject(r, "power");
    for (const Point &x : d) {
        cJSON_AddItemToArray(h, cJSON_CreateNumber(x.ghs));
        cJSON_AddItemToArray(t, cJSON_CreateNumber(x.temp));
        cJSON_AddItemToArray(p, cJSON_CreateNumber(x.power));
    }
    return r;
}

// ------------------------------------------------------------------ API: pools
static cJSON *pools_json()
{
    cJSON *r = skeleton("pools");
    cJSON *arr = cJSON_GetObjectItem(r, "pools");
    cJSON *shape = cJSON_Duplicate(cJSON_GetArrayItem(arr, 0), 1);
    while (cJSON_GetArraySize(arr)) cJSON_DeleteItemFromArray(arr, 0);
    cJSON *pl = cJSON_GetObjectItem(g_pools, "POOLS");
    for (int i = 0; i < 3 && shape; i++) {
        cJSON *p = cJSON_GetArrayItem(pl, i), *o = cJSON_Duplicate(shape, 1);
        std::string url = p ? str(p, "URL") : "";
        // stratum+tcp://host:port
        std::string hp = url.substr(url.find("://") == std::string::npos ? 0 : url.find("://") + 3);
        size_t c = hp.rfind(':');
        set_bool(o, "enabled", !url.empty() && str(p, "Status") != "Disabled");
        set_str(o, "url", c == std::string::npos ? hp : hp.substr(0, c));
        set_num(o, "port", c == std::string::npos ? 3333 : atoi(hp.c_str() + c + 1));
        set_str(o, "user", p ? str(p, "User") : "");
        set_str(o, "pass", "");
        set_num(o, "proto", 0);
        set_num(o, "weight", 100);
        cJSON_AddItemToArray(arr, o);
    }
    cJSON_Delete(shape);
    set_str(r, "mode", "failover");
    return r;
}

static void reboot_soon(int seconds)
{
    std::thread([seconds] {
        sleep(1);  // let the reply go out first
        std::string msg;
        if (!avalon::ascset("reboot," + std::to_string(seconds), &msg)) fprintf(stderr, "reboot refused: %s\n", msg.c_str());
    }).detach();
}

static std::string pools_post(const std::string &body)
{
    cJSON *j = cJSON_Parse(body.c_str());
    cJSON *arr = cJSON_GetObjectItem(j, "pools");
    if (!cJSON_IsArray(arr)) {
        cJSON_Delete(j);
        return "";
    }
    std::string fails;
    for (int i = 0; i < 3; i++) {
        cJSON *p = cJSON_GetArrayItem(arr, i);
        if (!p) break;
        std::string url = str(p, "url"), user = str(p, "user"), pass = str(p, "pass");
        if (pass.empty()) pass = "x";
        // a slot switched off: Canaan's disablepool acts at once (it refuses the last active one)
        cJSON *cur = cJSON_GetArrayItem(cJSON_GetObjectItem(g_pools, "POOLS"), i);
        const bool was_on = cur && !str(cur, "URL").empty() && str(cur, "Status") != "Disabled";
        const bool on = cJSON_IsTrue(cJSON_GetObjectItem(p, "enabled")) && !url.empty();
        if (!on || was_on != on) {
            if (cur && !str(cur, "URL").empty() && was_on != on) {
                cJSON *rq = avalon::call(on ? "enablepool" : "disablepool", std::to_string(i));
                std::string msg;
                if (!avalon::ok(rq, &msg)) fails += " pool " + std::to_string(i + 1) + ": " + msg + ";";
                cJSON_Delete(rq);
            }
            if (!on) continue;
        }
        // the parameter is comma separated: a comma inside a field can't be sent
        if (url.find(',') != std::string::npos || user.find(',') != std::string::npos || pass.find(',') != std::string::npos) {
            fails += " pool " + std::to_string(i + 1) + ": no commas allowed;";
            continue;
        }
        std::string full = "stratum+tcp://" + url + ":" + std::to_string((int) num(p, "port", 3333));
        cJSON *rq = avalon::call("setpool", std::to_string(i) + "," + full + "," + user + "," + pass);
        std::string msg;
        if (!avalon::ok(rq, &msg)) fails += " pool " + std::to_string(i + 1) + ": " + msg + ";";
        cJSON_Delete(rq);
    }
    cJSON_Delete(j);
    if (!fails.empty()) return "Not all saved:" + fails;
    inc_add("pool", "Pools changed from the web page");
    reboot_soon(3);
    return "Saved. The miner restarts in a few seconds to use them.";
}

// ------------------------------------------------------------------ API: settings
static std::string settings_post(const std::string &body)
{
    cJSON *j = cJSON_Parse(body.c_str());
    if (!cJSON_IsObject(j)) {
        cJSON_Delete(j);
        return "";
    }
    bool mode_changed = false;
    for (cJSON *it = j->child; it; it = it->next) {
        if (!it->string) continue;
        std::string k = it->string;
        bool secret = false;
        for (const char *s : SECRETS) secret |= k == s;
        if (secret && cJSON_IsString(it) && !it->valuestring[0]) continue;  // empty keeps the saved one
        if (k == "notifyClear") {
            set_str(g_cfg, "discord", "");
            set_str(g_cfg, "tgtoken", "");
            set_str(g_cfg, "tgchat", "");
            continue;
        }
        // apply when it differs from what runs, not only from what was saved: a
        // save while the miner didn't answer must still take effect
        if (k == "workmode" && running_mode() != (int) it->valuedouble) mode_changed = true;
        cJSON_DeleteItemFromObject(g_cfg, k.c_str());
        cJSON_AddItemToObject(g_cfg, k.c_str(), cJSON_Duplicate(it, 1));
    }
    cJSON_Delete(j);
    cfg_save();
    if (mode_changed) {
        apply_mode((int) num(g_cfg, "workmode", 1), "Tuning page");
    }
    return "Saved.";
}

static std::string logs_json(long since)
{
    std::string log = read_file(g_log);
    long size = (long) log.size();
    if (since > size || since < 0) since = 0;            // the log rotated
    if (size - since > 12 * 1024) since = size - 12 * 1024;  // the newest 12 kB
    cJSON *r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "next", (double) size);
    cJSON_AddNumberToObject(r, "ms", (double) (time(nullptr) - g_started) * 1000);
    cJSON_AddStringToObject(r, "text", log.substr((size_t) since).c_str());
    std::string s = print(r);
    cJSON_Delete(r);
    return s;
}

// ------------------------------------------------------------------ router
static void route(const http::Request &q, http::Response &r)
{
    auto json = [&](cJSON *j) {
        r.body = print(j);
        cJSON_Delete(j);
    };
    auto text = [&](const std::string &t, int code = 200) {
        r.type = "text/plain; charset=utf-8";
        r.status = code;
        r.body = t;
    };
    if (q.path == "/" || q.path == "/index.html") {
        std::string gz = read_file(g_share + "/index.html.gz");
        r.type = "text/html; charset=utf-8";
        if (!gz.empty() && q.header("accept-encoding").find("gzip") != std::string::npos) {
            r.body = gz;
            r.headers["Content-Encoding"] = "gzip";
        } else {
            r.body = read_file(g_share + "/index.html");
        }
        return;
    }
    if (q.path == "/favicon.ico") return text("", 204);
    if (q.path.rfind("/api/", 0) != 0) return text("Not found", 404);
    // same guard as the ESP32 firmware: writes need the header the UI sends
    if (q.method != "GET" && q.header("x-axeforge").empty()) return text("missing X-AxeForge header", 403);

    std::lock_guard<std::mutex> g(g_mx);
    const std::string &p = q.path;
    if (q.method == "GET") {
        if (p == "/api/status") return json(status_json());
        if (p == "/api/settings") {
            cJSON *c = cfg_public();
            set_num(c, "workmode", num(g_cfg, "workmode", 1));
            set_str(c, "hostname", host_name());
            return json(c);
        }
        if (p == "/api/pools") return json(pools_json());
        if (p == "/api/history") return json(series_json(g_hour, 30));
        if (p == "/api/stats") return json(series_json(g_day, 300));
        if (p == "/api/incidents") return json(cJSON_Duplicate(g_inc, 1));
        if (p == "/api/logs") {
            r.body = logs_json(atol(q.arg("since").c_str()));
            return;
        }
        if (p == "/api/swarm") {
            cJSON *s = skeleton("swarm");
            cJSON *m = cJSON_GetObjectItem(s, "miners"), *me = cJSON_GetArrayItem(m, 0);
            set_str(me, "ip", ip_of_miner());
            set_str(me, "name", "this miner");
            set_str(me, "kind", "AxeForge");
            set_str(me, "model", "Avalon Nano 3S");
            set_str(me, "version", AXEFORGE_NANO_VERSION);
            set_bool(me, "online", true);
            set_bool(me, "self", true);
            set_num(me, "hashrate", hashrate_ghs());
            set_num(me, "temp", num(mm(g_estats, "Hashinfo"), "TMax"));
            set_num(me, "power", power_w());
            set_num(me, "uptime", num(summary0(), "Elapsed"));
            set_num(me, "best", g_best);
            set_num(me, "accepted", num(summary0(), "Accepted"));
            set_num(me, "rejected", num(summary0(), "Rejected"));
            return json(s);
        }
        static const char *as_is[] = {"scoreboard", "selftest", "otp", "layout", "health", "psu"};
        for (const char *n : as_is)
            if (p == std::string("/api/") + n) return json(skeleton(n));
        return text("Not on the Nano 3S", 404);
    }
    // writes
    if (p == "/api/settings") {
        std::string m = settings_post(q.body);
        return m.empty() ? text("bad request", 400) : text(m);
    }
    if (p == "/api/pools") {
        std::string m = pools_post(q.body);
        return m.empty() ? text("bad request", 400) : text(m);
    }
    if (p == "/api/restart") {
        inc_add("boot", "Restart from the web page (" + q.peer + ")");
        reboot_soon(0);
        return text("Rebooting...");
    }
    if (p == "/api/incidents/clear") {
        cJSON_Delete(g_inc);
        g_inc = cJSON_CreateArray();
        write_file(g_data + "/axeforge-history.json", "[]");
        return text("History cleared.");
    }
    if (p == "/api/notify") {
        if (str(g_cfg, "discord").empty() && str(g_cfg, "tgtoken").empty()) return text("No channel set up.", 400);
        notify("test message from AxeForge");
        return text("Test message sent.");
    }
    return text("Not on the Nano 3S yet.", 400);
}

int main(int argc, char **argv)
{
    std::string api = "unix:/run/avalon_miner_api.sock";
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string a = argv[i];
        if (a == "--port") g_port = atoi(argv[i + 1]);
        else if (a == "--api") api = argv[i + 1];
        else if (a == "--share") g_share = argv[i + 1];
        else if (a == "--data") g_data = argv[i + 1];
        else if (a == "--log") g_log = argv[i + 1];
    }
    signal(SIGPIPE, SIG_IGN);
    avalon::set_endpoint(api);
    mkdir(g_data.c_str(), 0755);
    cfg_load();
    g_inc = cJSON_Parse(read_file(g_data + "/axeforge-history.json").c_str());
    if (!cJSON_IsArray(g_inc)) {
        cJSON_Delete(g_inc);
        g_inc = cJSON_CreateArray();
    }
    g_best = atof(read_file(g_data + "/axeforge-best").c_str());
    fprintf(stderr, "AxeForge %s for the Avalon Nano 3S: web UI on :%d, miner API %s\n", AXEFORGE_NANO_VERSION, g_port,
            api.c_str());
    std::thread(poll_loop).detach();
    if (!http::serve(g_port, route)) {
        fprintf(stderr, "can't listen on port %d\n", g_port);
        return 1;
    }
}
