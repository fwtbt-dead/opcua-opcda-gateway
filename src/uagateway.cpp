// UaGateway.exe - OPC UA client (remote) -> IPC -> LocalDaServer (OPC DA, localhost) + web UI.
#define _WIN32_WINNT 0x0501
#define WINVER 0x0501

#include "common.h"
#include "open62541.h"
#include "json.hpp"

#include <atomic>
#include <thread>
#include <mutex>
#include <map>
#include <vector>
#include <string>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <set>

using json = nlohmann::json;

static std::string g_exeDir;
static std::string g_configPath;

struct TagDef {
    std::string daName;
    std::string uaNodeId;
    std::string daType;
    std::string access;
};

struct Config {
    std::string endpoint;
    std::string username;
    std::string password;
    int reconnectMs;
    int webPort;
    std::vector<TagDef> tags;
    Config() : endpoint("opc.tcp://127.0.0.1:4840"), reconnectMs(5000), webPort(8081) {}
};

static std::mutex g_cfgMtx;
static Config g_cfg;

static std::mutex g_stateMtx;
struct TagState {
    std::string uaNodeId, daType, access, vtype, status;
    bool hasValue;
    json value;
    int quality;
    uint64_t ts;
    TagState() : vtype("string"), status("not subscribed"), hasValue(false), value(), quality(0), ts(0) {}
};
static std::map<std::string, TagState> g_states; // keyed by daName

static std::mutex g_statusMtx;
static std::string g_uaState = "disconnected";
static std::string g_uaMessage;

static std::atomic<bool> g_running(true);
static std::atomic<bool> g_reload(false);
static std::atomic<bool> g_uaConnected(false);
static std::atomic<bool> g_ipcConnected(false);
static SOCKET g_listenSock = INVALID_SOCKET;

// ---------------- JSON config ----------------
static void configFromJson(const json& j, Config& c) {
    c.endpoint = j.value("endpoint", "opc.tcp://127.0.0.1:4840");
    c.username = j.value("username", "");
    c.password = j.value("password", "");
    c.reconnectMs = j.value("reconnectMs", 5000);
    if(c.reconnectMs < 500) c.reconnectMs = 500;
    c.webPort = j.value("webPort", 8081);
    if(c.webPort < 1 || c.webPort > 65535) c.webPort = 8081;
    c.tags.clear();
    if(j.contains("tags") && j["tags"].is_array()) {
        for(size_t i = 0; i < j["tags"].size(); i++) {
            const json& t = j["tags"][i];
            TagDef d;
            d.daName = t.value("daName", "");
            d.uaNodeId = t.value("uaNodeId", "");
            d.daType = t.value("daType", "auto");
            d.access = t.value("access", "RO");
            if(!d.daName.empty() && !d.uaNodeId.empty()) c.tags.push_back(d);
        }
    }
}

static json configToJson(const Config& c) {
    json j;
    j["endpoint"] = c.endpoint;
    j["username"] = c.username;
    j["password"] = c.password;
    j["reconnectMs"] = c.reconnectMs;
    j["webPort"] = c.webPort;
    json tags = json::array();
    for(size_t i = 0; i < c.tags.size(); i++) {
        json t;
        t["daName"] = c.tags[i].daName;
        t["uaNodeId"] = c.tags[i].uaNodeId;
        t["daType"] = c.tags[i].daType.empty() ? "auto" : c.tags[i].daType;
        t["access"] = c.tags[i].access.empty() ? "RO" : c.tags[i].access;
        tags.push_back(t);
    }
    j["tags"] = tags;
    return j;
}

static void ensureStatesForConfig(const Config& c) {
    std::set<std::string> names;
    for(size_t i = 0; i < c.tags.size(); i++) names.insert(c.tags[i].daName);
    std::lock_guard<std::mutex> lk(g_stateMtx);
    for(std::map<std::string, TagState>::iterator it = g_states.begin(); it != g_states.end(); ) {
        if(names.find(it->first) == names.end()) g_states.erase(it++);
        else ++it;
    }
    for(size_t i = 0; i < c.tags.size(); i++) {
        TagState& st = g_states[c.tags[i].daName];
        st.uaNodeId = c.tags[i].uaNodeId;
        st.daType = c.tags[i].daType;
        st.access = c.tags[i].access;
    }
}

static void loadConfig() {
    std::string txt = gw::readTextFile(g_configPath);
    Config c;
    if(!txt.empty()) {
        try {
            json j = json::parse(txt);
            configFromJson(j, c);
        } catch(...) {
            gw::logWarn("Config parse error, using defaults");
        }
    } else {
        std::string example = gw::readTextFile(gw::joinPath(g_exeDir, "config.example.json"));
        if(!example.empty()) {
            try { configFromJson(json::parse(example), c); } catch(...) {}
        }
        gw::writeTextFile(g_configPath, configToJson(c).dump(2));
    }
    {
        std::lock_guard<std::mutex> lk(g_cfgMtx);
        g_cfg = c;
    }
    ensureStatesForConfig(c);
}

static bool saveConfig(const Config& c) {
    return gw::writeTextFile(g_configPath, configToJson(c).dump(2));
}

// ---------------- IPC client ----------------
static std::mutex g_ipcMtx;
static HANDLE g_pipe = INVALID_HANDLE_VALUE;
static PROCESS_INFORMATION g_daProc;
static bool g_daProcValid = false;

static bool ipcWriteRaw(const std::string& line) {
    std::lock_guard<std::mutex> lk(g_ipcMtx);
    if(g_pipe == INVALID_HANDLE_VALUE) return false;
    std::string data = line + "\n";
    size_t off = 0;
    while(off < data.size()) {
        DWORD wr = 0;
        if(!WriteFile(g_pipe, data.data() + off, (DWORD)(data.size() - off), &wr, NULL) || wr == 0)
            return false;
        off += wr;
    }
    return true;
}

static bool ipcSendJson(const json& j) {
    return ipcWriteRaw(j.dump());
}

static json makeSetConfigJson() {
    Config c;
    { std::lock_guard<std::mutex> lk(g_cfgMtx); c = g_cfg; }
    json j;
    j["type"] = "set_config";
    json tags = json::array();
    for(size_t i = 0; i < c.tags.size(); i++) {
        json t;
        t["daName"] = c.tags[i].daName;
        t["daType"] = c.tags[i].daType.empty() ? "auto" : c.tags[i].daType;
        t["access"] = c.tags[i].access.empty() ? "RO" : c.tags[i].access;
        tags.push_back(t);
    }
    j["tags"] = tags;
    return j;
}

static void sendUaStatusIpc(bool connected) {
    json j;
    j["type"] = "status";
    j["uaConnected"] = connected;
    ipcSendJson(j);
}

static void spawnLocalDaIfNeeded() {
    if(g_daProcValid) {
        DWORD ec = 0;
        if(GetExitCodeProcess(g_daProc.hProcess, &ec) && ec == STILL_ACTIVE) return;
        CloseHandle(g_daProc.hProcess);
        g_daProcValid = false;
    }
    std::string exe = gw::joinPath(g_exeDir, "LocalDaServer.exe");
    std::string cmd = "\"" + exe + "\"";
    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    if(CreateProcessA(exe.c_str(), &cmd[0], NULL, NULL, FALSE, CREATE_NO_WINDOW,
                      NULL, g_exeDir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        g_daProc = pi;
        g_daProcValid = true;
        gw::logInfo("Started LocalDaServer.exe pid=" + std::to_string((unsigned long)pi.dwProcessId));
    } else {
        gw::logWarn("Failed to start LocalDaServer.exe, error=" + std::to_string((unsigned long)GetLastError()));
    }
}

static void ipcThreadMain() {
    std::string rbuf;
    ULONGLONG lastSpawnTry = 0;
    while(g_running) {
        if(g_pipe == INVALID_HANDLE_VALUE) {
            g_ipcConnected = false;
            HANDLE h = CreateFileA(gw::kPipeName(), GENERIC_READ | GENERIC_WRITE, 0, NULL,
                                   OPEN_EXISTING, 0, NULL);
            if(h == INVALID_HANDLE_VALUE) {
                ULONGLONG now = GetTickCount();
                if(now - lastSpawnTry > 3000) {
                    lastSpawnTry = now;
                    spawnLocalDaIfNeeded();
                }
                // wait up to 500 ms for appearance
                for(int i = 0; i < 25 && g_running; i++) {
                    Sleep(20);
                    h = CreateFileA(gw::kPipeName(), GENERIC_READ | GENERIC_WRITE, 0, NULL,
                                    OPEN_EXISTING, 0, NULL);
                    if(h != INVALID_HANDLE_VALUE) break;
                }
                if(h == INVALID_HANDLE_VALUE) continue;
            }
            {
                std::lock_guard<std::mutex> lk(g_ipcMtx);
                g_pipe = h;
            }
            rbuf.clear();
            g_ipcConnected = true;
            gw::logInfo("Connected to LocalDaServer IPC pipe");
            json hello; hello["type"] = "hello"; hello["version"] = 1;
            ipcSendJson(hello);
            ipcSendJson(makeSetConfigJson());
            sendUaStatusIpc(g_uaConnected.load());
            continue;
        }
        HANDLE h;
        { std::lock_guard<std::mutex> lk(g_ipcMtx); h = g_pipe; }
        DWORD avail = 0;
        if(!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) {
            {
                std::lock_guard<std::mutex> lk(g_ipcMtx);
                if(g_pipe == h) { CloseHandle(g_pipe); g_pipe = INVALID_HANDLE_VALUE; }
            }
            g_ipcConnected = false;
            gw::logWarn("LocalDaServer IPC disconnected");
            rbuf.clear();
            Sleep(200);
            continue;
        }
        if(avail == 0) { Sleep(20); continue; }
        char tmp[8192];
        DWORD want = avail > sizeof(tmp) ? (DWORD)sizeof(tmp) : avail;
        DWORD rd = 0;
        if(!ReadFile(h, tmp, want, &rd, NULL) || rd == 0) {
            {
                std::lock_guard<std::mutex> lk(g_ipcMtx);
                if(g_pipe == h) { CloseHandle(g_pipe); g_pipe = INVALID_HANDLE_VALUE; }
            }
            g_ipcConnected = false;
            Sleep(200);
            continue;
        }
        rbuf.append(tmp, rd);
        size_t nl;
        while((nl = rbuf.find('\n')) != std::string::npos) {
            std::string line = rbuf.substr(0, nl);
            if(!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);
            rbuf.erase(0, nl + 1);
            if(line.empty()) continue;
            try {
                json j = json::parse(line);
                std::string type = j.value("type", "");
                if(type == "ack" && j.contains("op")) {
                    gw::logInfo("LocalDaServer ack: " + j.value("op", std::string("")));
                }
            } catch(...) {}
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_ipcMtx);
        if(g_pipe != INVALID_HANDLE_VALUE) { CloseHandle(g_pipe); g_pipe = INVALID_HANDLE_VALUE; }
    }
}

// ---------------- UA helpers ----------------
static std::string uaStringToStd(const UA_String& s) {
    if(!s.data || s.length == 0) return std::string();
    return std::string((const char*)s.data, s.length);
}

static std::string nodeIdToStd(const UA_NodeId& id) {
    UA_String out;
    UA_String_init(&out);
    if(UA_NodeId_print(&id, &out) != UA_STATUSCODE_GOOD) return std::string();
    std::string s = uaStringToStd(out);
    UA_String_clear(&out);
    return s;
}

static uint64_t uaDateTimeToUnixMs(UA_DateTime dt) {
    if(dt <= 0) return 0;
    int64_t ms = (int64_t)(dt / 10000LL) - 11644473600000LL;
    if(ms < 0) return 0;
    return (uint64_t)ms;
}

static bool variantToJson(const UA_Variant& v, json& outVal, std::string& vtype) {
    outVal = json();
    vtype = "string";
    if(!v.data || !v.type) { outVal = ""; return false; }
    if(!UA_Variant_isScalar(&v)) {
        // arrays / nested types are not translated in MVP
        outVal = "";
        vtype = "string";
        return false;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_BOOLEAN])) {
        vtype = "bool"; outVal = (*(const UA_Boolean*)v.data) ? true : false; return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_SBYTE])) {
        vtype = "int8"; outVal = (int)*(const UA_SByte*)v.data; return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_BYTE])) {
        vtype = "uint8"; outVal = (unsigned)*(const UA_Byte*)v.data; return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_INT16])) {
        vtype = "int16"; outVal = (int)*(const UA_Int16*)v.data; return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_UINT16])) {
        vtype = "uint16"; outVal = (unsigned)*(const UA_UInt16*)v.data; return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_INT32])) {
        vtype = "int32"; outVal = *(const UA_Int32*)v.data; return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_UINT32])) {
        vtype = "uint32"; outVal = *(const UA_UInt32*)v.data; return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_INT64])) {
        vtype = "int64"; outVal = (long long)*(const UA_Int64*)v.data; return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_UINT64])) {
        vtype = "uint64"; outVal = (unsigned long long)*(const UA_UInt64*)v.data; return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_FLOAT])) {
        vtype = "float"; outVal = (double)*(const UA_Float*)v.data; return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_DOUBLE])) {
        vtype = "double"; outVal = *(const UA_Double*)v.data; return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_STRING])) {
        vtype = "string";
        outVal = uaStringToStd(*(const UA_String*)v.data);
        return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_BYTESTRING])) {
        vtype = "bytestring";
        outVal = uaStringToStd(*(const UA_ByteString*)v.data);
        return true;
    }
    if(UA_Variant_hasScalarType(&v, &UA_TYPES[UA_TYPES_DATETIME])) {
        vtype = "datetime";
        outVal = (uint64_t)uaDateTimeToUnixMs(*(const UA_DateTime*)v.data);
        return true;
    }
    outVal = "";
    vtype = "string";
    return false;
}

static std::string qualityName(int q) {
    if(q >= 192) return "good";
    if(q >= 64) return "uncertain";
    return "bad";
}

static void publishValue(const std::string& daName, const UA_Variant* var, bool hasValue,
                         UA_StatusCode sc, uint64_t tsMs) {
    if(daName.empty()) return;
    json val;
    std::string vtype = "string";
    bool supported = false;
    if(hasValue && var) supported = variantToJson(*var, val, vtype);
    if(!hasValue) { val = json(); vtype = "string"; }
    int quality = 0;
    if(hasValue && supported) {
        if((sc & 0xC0000000u) == 0) quality = 192;
        else if((sc & 0x40000000u) != 0) quality = 64;
        else quality = 0;
    } else if(hasValue && !supported) {
        quality = 64;
    }
    if(tsMs == 0) tsMs = gw::nowUnixMs();
    {
        std::lock_guard<std::mutex> lk(g_stateMtx);
        TagState& st = g_states[daName];
        st.hasValue = hasValue && supported;
        st.value = val;
        st.vtype = vtype;
        st.quality = quality;
        st.ts = tsMs;
        st.status = hasValue ? (supported ? qualityName(quality) : "unsupported type") : "no value";
    }
    json upd;
    upd["daName"] = daName;
    upd["vtype"] = vtype;
    upd["value"] = val;
    upd["quality"] = quality;
    upd["ts"] = (uint64_t)tsMs;
    json msg;
    msg["type"] = "tag_update";
    msg["updates"] = json::array({upd});
    ipcSendJson(msg);
}

struct MonBinding {
    std::string daName;
};

static void dataChangeHandler(UA_Client* client, UA_UInt32 subId, void* subCtx,
                              UA_UInt32 monId, void* monCtx, UA_DataValue* value) {
    (void)client; (void)subId; (void)subCtx; (void)monId;
    MonBinding* b = (MonBinding*)monCtx;
    if(!b || !value) return;
    bool hasVal = value->hasValue != 0;
    UA_StatusCode sc = value->status;
    uint64_t ts = 0;
    if(value->hasSourceTimestamp) ts = uaDateTimeToUnixMs(value->sourceTimestamp);
    else if(value->hasServerTimestamp) ts = uaDateTimeToUnixMs(value->serverTimestamp);
    if(ts == 0) ts = gw::nowUnixMs();
    publishValue(b->daName, &value->value, hasVal, sc, ts);
}

static void setUaStatus(const std::string& state, const std::string& msg) {
    std::lock_guard<std::mutex> lk(g_statusMtx);
    g_uaState = state;
    g_uaMessage = msg;
}

static void markAllBad(const std::string& reason) {
    Config c;
    { std::lock_guard<std::mutex> lk(g_cfgMtx); c = g_cfg; }
    if(c.tags.empty()) return;
    json updates = json::array();
    uint64_t now = gw::nowUnixMs();
    {
        std::lock_guard<std::mutex> lk(g_stateMtx);
        for(size_t i = 0; i < c.tags.size(); i++) {
            TagState& st = g_states[c.tags[i].daName];
            st.quality = 0;
            st.status = reason;
            st.ts = now;
            json u;
            u["daName"] = c.tags[i].daName;
            u["vtype"] = st.vtype.empty() ? "string" : st.vtype;
            u["value"] = st.hasValue ? st.value : json();
            u["quality"] = 0;
            u["ts"] = (uint64_t)now;
            updates.push_back(u);
        }
    }
    json msg;
    msg["type"] = "tag_update";
    msg["updates"] = updates;
    ipcSendJson(msg);
}

static void waitInterruptible(int ms) {
    int waited = 0;
    while(waited < ms && g_running && !g_reload) {
        Sleep(100);
        waited += 100;
    }
}

static UA_Client* makeUaClient(int timeoutMs) {
    UA_Client* c = UA_Client_new();
    if(timeoutMs > 0) {
        UA_ClientConfig* cc = UA_Client_getConfig(c);
        if(cc) cc->timeout = (UA_UInt32)timeoutMs;
    }
    return c;
}

static void uaThreadMain() {
    while(g_running) {
        Config cfg;
        { std::lock_guard<std::mutex> lk(g_cfgMtx); cfg = g_cfg; }
        g_reload = false;
        if(cfg.endpoint.empty()) {
            setUaStatus("disconnected", "endpoint is empty");
            waitInterruptible(1000);
            continue;
        }
        setUaStatus("connecting", "connecting to " + cfg.endpoint);
        UA_Client* client = makeUaClient(5000);
        UA_StatusCode sc;
        if(cfg.username.empty())
            sc = UA_Client_connect(client, cfg.endpoint.c_str());
        else
            sc = UA_Client_connectUsername(client, cfg.endpoint.c_str(),
                                           cfg.username.c_str(), cfg.password.c_str());
        if(sc != UA_STATUSCODE_GOOD) {
            std::string msg = std::string("connect failed: ") + UA_StatusCode_name(sc);
            setUaStatus("error", msg);
            gw::logWarn("UA " + msg + " (" + cfg.endpoint + ")");
            UA_Client_delete(client);
            if(g_ipcConnected) sendUaStatusIpc(false);
            waitInterruptible(cfg.reconnectMs);
            continue;
        }
        g_uaConnected = true;
        setUaStatus("connected", cfg.endpoint);
        gw::logInfo("UA connected: " + cfg.endpoint);
        if(g_ipcConnected) sendUaStatusIpc(true);

        UA_CreateSubscriptionRequest sreq = UA_CreateSubscriptionRequest_default();
        sreq.requestedPublishingInterval = 250.0;
        sreq.requestedLifetimeCount = 1000;
        sreq.requestedMaxKeepAliveCount = 100;
        UA_CreateSubscriptionResponse sresp =
            UA_Client_Subscriptions_create(client, sreq, NULL, NULL, NULL);
        bool subOk = (sresp.responseHeader.serviceResult == UA_STATUSCODE_GOOD);
        UA_UInt32 subId = sresp.subscriptionId;
        if(!subOk) {
            gw::logWarn(std::string("UA subscription failed: ") +
                        UA_StatusCode_name(sresp.responseHeader.serviceResult));
        }

        std::vector<MonBinding*> bindings;
        for(size_t i = 0; i < cfg.tags.size(); i++) {
            const TagDef& td = cfg.tags[i];
            if(td.uaNodeId.empty()) continue;
            UA_String nstr = UA_String_fromChars(td.uaNodeId.c_str());
            UA_NodeId nid;
            UA_NodeId_init(&nid);
            UA_StatusCode ps = UA_NodeId_parse(&nid, nstr);
            UA_String_clear(&nstr);
            if(ps != UA_STATUSCODE_GOOD) {
                {
                    std::lock_guard<std::mutex> lk(g_stateMtx);
                    TagState& st = g_states[td.daName];
                    st.status = "bad nodeId";
                    st.quality = 0;
                }
                gw::logWarn("Bad UA NodeId for " + td.daName + ": " + td.uaNodeId);
                continue;
            }
            MonBinding* b = new MonBinding();
            b->daName = td.daName;
            bindings.push_back(b);
            if(subOk) {
                UA_MonitoredItemCreateRequest mreq = UA_MonitoredItemCreateRequest_default(nid);
                mreq.requestedParameters.samplingInterval = 250.0;
                mreq.requestedParameters.queueSize = 10;
                UA_MonitoredItemCreateResult mres = UA_Client_MonitoredItems_createDataChange(
                    client, subId, UA_TIMESTAMPSTORETURN_BOTH, mreq, b, dataChangeHandler, NULL);
                if(mres.statusCode != UA_STATUSCODE_GOOD) {
                    gw::logWarn("MonitoredItem create failed for " + td.daName + ": " +
                                UA_StatusCode_name(mres.statusCode));
                    std::lock_guard<std::mutex> lk(g_stateMtx);
                    g_states[td.daName].status = std::string("subscribe error: ") +
                                                UA_StatusCode_name(mres.statusCode);
                }
                UA_MonitoredItemCreateResult_clear(&mres);
            }
            // initial read
            UA_Variant v;
            UA_Variant_init(&v);
            UA_StatusCode rs = UA_Client_readValueAttribute(client, nid, &v);
            bool hasVal = (rs == UA_STATUSCODE_GOOD);
            uint64_t ts = gw::nowUnixMs();
            publishValue(td.daName, &v, hasVal, rs, ts);
            UA_Variant_clear(&v);
            UA_NodeId_clear(&nid);
        }

        while(g_running && !g_reload) {
            UA_StatusCode ir = UA_Client_run_iterate(client, 200);
            UA_SecureChannelState chs;
            UA_SessionState sss;
            UA_StatusCode cst = UA_STATUSCODE_GOOD;
            UA_Client_getState(client, &chs, &sss, &cst);
            if(ir != UA_STATUSCODE_GOOD || cst != UA_STATUSCODE_GOOD) {
                gw::logWarn(std::string("UA connection lost: ") + UA_StatusCode_name(ir) +
                            " / " + UA_StatusCode_name(cst));
                break;
            }
        }

        // cleanup
        UA_Client_disconnect(client);
        UA_Client_delete(client);
        for(size_t i = 0; i < bindings.size(); i++) delete bindings[i];
        bindings.clear();
        g_uaConnected = false;
        setUaStatus("disconnected", "connection closed");
        if(g_ipcConnected) sendUaStatusIpc(false);
        markAllBad("disconnected");
        if(g_running && !g_reload) waitInterruptible(cfg.reconnectMs);
    }
    g_uaConnected = false;
}

// ---------------- UA discovery / browse (temporary clients) ----------------
static std::string normalizeEndpoint(const std::string& raw) {
    std::string s = gw::trim(raw);
    if(s.empty()) return s;
    if(s.find("://") == std::string::npos) s = "opc.tcp://" + s;
    size_t p = s.find("://");
    std::string rest = s.substr(p + 3);
    // default port if missing in host part
    size_t slash = rest.find('/');
    std::string hostport = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    if(hostport.find(':') == std::string::npos) {
        if(slash == std::string::npos) s += ":4840";
        else s = s.substr(0, p + 3) + hostport + ":4840" + rest.substr(slash);
    }
    return s;
}

static json doDiscover(const std::string& rawInput) {
    json out;
    Config cfg;
    { std::lock_guard<std::mutex> lk(g_cfgMtx); cfg = g_cfg; }
    std::string url = rawInput.empty() ? cfg.endpoint : normalizeEndpoint(rawInput);
    out["url"] = url;
    UA_Client* c = makeUaClient(5000);
    size_t n = 0;
    UA_EndpointDescription* eps = NULL;
    UA_StatusCode sc = UA_Client_getEndpoints(c, url.c_str(), &n, &eps);
    out["endpointsStatus"] = (int)sc;
    out["endpointsStatusName"] = UA_StatusCode_name(sc);
    json earr = json::array();
    if(sc == UA_STATUSCODE_GOOD && eps) {
        for(size_t i = 0; i < n; i++) {
            json e;
            e["endpointUrl"] = uaStringToStd(eps[i].endpointUrl);
            e["securityPolicyUri"] = uaStringToStd(eps[i].securityPolicyUri);
            e["securityMode"] = (int)eps[i].securityMode;
            e["serverName"] = uaStringToStd(eps[i].server.applicationName.text);
            e["applicationUri"] = uaStringToStd(eps[i].server.applicationUri);
            json uts = json::array();
            for(size_t k = 0; k < eps[i].userIdentityTokensSize; k++)
                uts.push_back((int)eps[i].userIdentityTokens[k].tokenType);
            e["userTokenTypes"] = uts;
            earr.push_back(e);
        }
        UA_Array_delete(eps, n, &UA_TYPES[UA_TYPES_ENDPOINTDESCRIPTION]);
    }
    out["endpoints"] = earr;
    size_t sn = 0;
    UA_ApplicationDescription* srvs = NULL;
    UA_StatusCode fs = UA_Client_findServers(c, url.c_str(), 0, NULL, 0, NULL, &sn, &srvs);
    out["findServersStatus"] = (int)fs;
    out["findServersStatusName"] = UA_StatusCode_name(fs);
    json sarr = json::array();
    if(fs == UA_STATUSCODE_GOOD && srvs) {
        for(size_t i = 0; i < sn; i++) {
            json s;
            s["applicationName"] = uaStringToStd(srvs[i].applicationName.text);
            s["applicationUri"] = uaStringToStd(srvs[i].applicationUri);
            s["productUri"] = uaStringToStd(srvs[i].productUri);
            s["applicationType"] = (int)srvs[i].applicationType;
            json durls = json::array();
            for(size_t k = 0; k < srvs[i].discoveryUrlsSize; k++)
                durls.push_back(uaStringToStd(srvs[i].discoveryUrls[k]));
            s["discoveryUrls"] = durls;
            sarr.push_back(s);
        }
        UA_Array_delete(srvs, sn, &UA_TYPES[UA_TYPES_APPLICATIONDESCRIPTION]);
    }
    out["servers"] = sarr;
    UA_Client_delete(c);
    return out;
}

static json doBrowse(const std::string& nodeIdStr, const std::string& endpoint,
                     const std::string& username, const std::string& password) {
    json out;
    out["nodeId"] = nodeIdStr;
    UA_Client* c = makeUaClient(5000);
    UA_StatusCode sc;
    if(endpoint.empty()) {
        out["ok"] = false; out["error"] = "endpoint is empty";
        UA_Client_delete(c);
        return out;
    }
    if(username.empty()) sc = UA_Client_connect(c, endpoint.c_str());
    else sc = UA_Client_connectUsername(c, endpoint.c_str(), username.c_str(), password.c_str());
    if(sc != UA_STATUSCODE_GOOD) {
        out["ok"] = false;
        out["error"] = std::string("connect failed: ") + UA_StatusCode_name(sc);
        UA_Client_delete(c);
        return out;
    }
    UA_NodeId nid;
    UA_NodeId_init(&nid);
    if(nodeIdStr.empty()) {
        nid = UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER);
    } else {
        UA_String ns = UA_String_fromChars(nodeIdStr.c_str());
        UA_StatusCode ps = UA_NodeId_parse(&nid, ns);
        UA_String_clear(&ns);
        if(ps != UA_STATUSCODE_GOOD) {
            out["ok"] = false; out["error"] = "bad nodeId";
            UA_NodeId_clear(&nid);
            UA_Client_disconnect(c);
            UA_Client_delete(c);
            return out;
        }
    }
    UA_BrowseDescription bd;
    UA_BrowseDescription_init(&bd);
    bd.nodeId = nid;
    bd.browseDirection = UA_BROWSEDIRECTION_FORWARD;
    bd.referenceTypeId = UA_NODEID_NUMERIC(0, UA_NS0ID_HIERARCHICALREFERENCES);
    bd.includeSubtypes = true;
    bd.nodeClassMask = UA_NODECLASS_UNSPECIFIED;
    bd.resultMask = UA_BROWSERESULTMASK_ALL;
    UA_BrowseResult br = UA_Client_browse(c, NULL, 0, &bd);
    json arr = json::array();
    if(br.statusCode != UA_STATUSCODE_GOOD) {
        out["ok"] = false;
        out["error"] = std::string("browse failed: ") + UA_StatusCode_name(br.statusCode);
    } else {
        out["ok"] = true;
        for(size_t i = 0; i < br.referencesSize; i++) {
            const UA_ReferenceDescription& r = br.references[i];
            json e;
            e["nodeId"] = nodeIdToStd(r.nodeId.nodeId);
            e["browseName"] = uaStringToStd(r.browseName.name);
            e["displayName"] = uaStringToStd(r.displayName.text);
            e["nodeClass"] = (int)r.nodeClass;
            e["isForward"] = r.isForward != 0;
            e["typeDefinition"] = nodeIdToStd(r.typeDefinition.nodeId);
            arr.push_back(e);
        }
        out["references"] = arr;
    }
    UA_BrowseResult_clear(&br);
    UA_NodeId_clear(&nid);
    UA_Client_disconnect(c);
    UA_Client_delete(c);
    return out;
}

// ---------------- HTTP server ----------------
static std::string httpReason(int code) {
    switch(code) {
        case 200: return "OK";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 413: return "Payload Too Large";
        case 500: return "Internal Server Error";
        default: return "OK";
    }
}

static void sendAll(SOCKET s, const std::string& data) {
    size_t off = 0;
    while(off < data.size()) {
        int n = send(s, data.data() + off, (int)std::min<size_t>(data.size() - off, 65536), 0);
        if(n <= 0) break;
        off += (size_t)n;
    }
}

static void httpReply(SOCKET s, int code, const std::string& contentType, const std::string& body) {
    char hdr[512];
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %d\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
        code, httpReason(code).c_str(), contentType.c_str(), (int)body.size());
    sendAll(s, std::string(hdr) + body);
}

static void httpJson(SOCKET s, int code, const json& j) {
    httpReply(s, code, "application/json; charset=utf-8", j.dump());
}

static void httpStatic(SOCKET s, const std::string& path) {
    std::string name;
    std::string ctype = "text/plain; charset=utf-8";
    if(path == "/" || path == "/index.html") { name = "index.html"; ctype = "text/html; charset=utf-8"; }
    else if(path == "/app.js") { name = "app.js"; ctype = "application/javascript; charset=utf-8"; }
    else if(path == "/style.css") { name = "style.css"; ctype = "text/css; charset=utf-8"; }
    else if(path == "/favicon.ico") { httpReply(s, 204, "image/x-icon", ""); return; }
    else { httpReply(s, 404, "text/plain; charset=utf-8", "Not found"); return; }
    std::string data = gw::readTextFile(gw::joinPath(gw::joinPath(g_exeDir, "web"), name));
    if(data.empty()) { httpReply(s, 404, "text/plain; charset=utf-8", "File not found: web\\" + name); return; }
    httpReply(s, 200, ctype, data);
}

static json statusJson() {
    json j;
    {
        std::lock_guard<std::mutex> lk(g_statusMtx);
        j["uaState"] = g_uaState;
        j["uaMessage"] = g_uaMessage;
    }
    Config c;
    { std::lock_guard<std::mutex> lk(g_cfgMtx); c = g_cfg; }
    j["endpoint"] = c.endpoint;
    j["webPort"] = c.webPort;
    j["daConnected"] = g_ipcConnected.load();
    j["uaConnected"] = g_uaConnected.load();
    j["now"] = (uint64_t)gw::nowUnixMs();
    json tags = json::array();
    std::lock_guard<std::mutex> lk(g_stateMtx);
    for(size_t i = 0; i < c.tags.size(); i++) {
        const TagDef& td = c.tags[i];
        std::map<std::string, TagState>::iterator it = g_states.find(td.daName);
        TagState st;
        if(it != g_states.end()) st = it->second;
        json tj;
        tj["daName"] = td.daName;
        tj["uaNodeId"] = td.uaNodeId;
        tj["daType"] = td.daType;
        tj["access"] = td.access;
        tj["hasValue"] = st.hasValue;
        tj["value"] = st.hasValue ? st.value : json();
        tj["vtype"] = st.vtype;
        tj["quality"] = st.quality;
        tj["qualityName"] = qualityName(st.quality);
        tj["ts"] = (uint64_t)st.ts;
        tj["status"] = st.status;
        tags.push_back(tj);
    }
    j["tags"] = tags;
    return j;
}

static std::string urlDecode(const std::string& s) {
    std::string out;
    for(size_t i = 0; i < s.size(); i++) {
        if(s[i] == '%' && i + 2 < s.size()) {
            char hex[3] = {s[i+1], s[i+2], 0};
            out.push_back((char)strtol(hex, NULL, 16));
            i += 2;
        } else if(s[i] == '+') out.push_back(' ');
        else out.push_back(s[i]);
    }
    return out;
}

static void handleApi(SOCKET s, const std::string& method, const std::string& path,
                      const std::string& body) {
    if(method == "GET" && path == "/api/status") {
        httpJson(s, 200, statusJson());
        return;
    }
    if(method == "GET" && path == "/api/config") {
        Config c;
        { std::lock_guard<std::mutex> lk(g_cfgMtx); c = g_cfg; }
        httpJson(s, 200, configToJson(c));
        return;
    }
    if(method == "POST" && path == "/api/config") {
        json j = json::parse(body, nullptr, false);
        if(j.is_discarded() || !j.is_object()) {
            json e; e["ok"] = false; e["error"] = "invalid JSON";
            httpJson(s, 400, e); return;
        }
        Config c;
        {
            std::lock_guard<std::mutex> lk(g_cfgMtx);
            configFromJson(j, c);
            g_cfg = c;
        }
        bool saved = saveConfig(c);
        ensureStatesForConfig(c);
        g_reload = true;
        ipcSendJson(makeSetConfigJson());
        json r; r["ok"] = saved; r["saved"] = saved;
        httpJson(s, 200, r);
        return;
    }
    if(method == "POST" && path == "/api/discover") {
        json j = json::parse(body, nullptr, false);
        std::string input;
        if(!j.is_discarded() && j.is_object()) {
            input = j.value("url", j.value("endpoint", j.value("host", "")));
        }
        json r = doDiscover(input);
        r["ok"] = (r.value("endpointsStatus", -1) == 0);
        httpJson(s, 200, r);
        return;
    }
    if(method == "POST" && path == "/api/browse") {
        json j = json::parse(body, nullptr, false);
        if(j.is_discarded() || !j.is_object()) {
            json e; e["ok"] = false; e["error"] = "invalid JSON";
            httpJson(s, 400, e); return;
        }
        std::string nodeId = j.value("nodeId", "");
        Config c;
        { std::lock_guard<std::mutex> lk(g_cfgMtx); c = g_cfg; }
        json r = doBrowse(nodeId, c.endpoint, c.username, c.password);
        httpJson(s, 200, r);
        return;
    }
    if(method == "POST" && path == "/api/reconnect") {
        g_reload = true;
        json r; r["ok"] = true;
        httpJson(s, 200, r);
        return;
    }
    json e; e["ok"] = false; e["error"] = "unknown API endpoint";
    httpJson(s, 404, e);
}

static void httpClientThread(SOCKET s) {
    DWORD timeout = 15000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof(timeout));
    std::string req;
    char buf[8192];
    size_t headerEnd = std::string::npos;
    while(headerEnd == std::string::npos && req.size() < 1024 * 1024) {
        int n = recv(s, buf, sizeof(buf), 0);
        if(n <= 0) break;
        req.append(buf, n);
        headerEnd = req.find("\r\n\r\n");
    }
    if(headerEnd == std::string::npos) { httpReply(s, 400, "text/plain", "Bad request"); closesocket(s); return; }
    std::string head = req.substr(0, headerEnd);
    std::string body = req.substr(headerEnd + 4);
    size_t lineEnd = head.find("\r\n");
    std::string first = (lineEnd == std::string::npos) ? head : head.substr(0, lineEnd);
    size_t sp1 = first.find(' ');
    size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : first.find(' ', sp1 + 1);
    if(sp1 == std::string::npos || sp2 == std::string::npos) {
        httpReply(s, 400, "text/plain", "Bad request"); closesocket(s); return;
    }
    std::string method = first.substr(0, sp1);
    std::string rawPath = first.substr(sp1 + 1, sp2 - sp1 - 1);
    std::string path = rawPath;
    size_t q = path.find('?');
    if(q != std::string::npos) path = path.substr(0, q);
    path = urlDecode(path);
    size_t contentLen = 0;
    size_t pos = 0;
    while(pos < head.size()) {
        size_t e = head.find("\r\n", pos);
        std::string line = (e == std::string::npos) ? head.substr(pos) : head.substr(pos, e - pos);
        pos = (e == std::string::npos) ? head.size() : e + 2;
        size_t col = line.find(':');
        if(col != std::string::npos) {
            std::string k = gw::toLower(gw::trim(line.substr(0, col)));
            std::string v = gw::trim(line.substr(col + 1));
            if(k == "content-length") contentLen = (size_t)strtoul(v.c_str(), NULL, 10);
        }
    }
    if(contentLen > 4 * 1024 * 1024) {
        httpReply(s, 413, "text/plain", "Payload too large"); closesocket(s); return;
    }
    while(body.size() < contentLen) {
        int n = recv(s, buf, sizeof(buf), 0);
        if(n <= 0) break;
        body.append(buf, n);
    }
    if(body.size() > contentLen) body.resize(contentLen);
    try {
        if(path.compare(0, 5, "/api/") == 0) handleApi(s, method, path, body);
        else if(method == "GET") httpStatic(s, path);
        else httpJson(s, 405, json({{"ok", false}, {"error", "method not allowed"}}));
    } catch(const std::exception& ex) {
        json e; e["ok"] = false; e["error"] = ex.what();
        httpJson(s, 500, e);
    } catch(...) {
        json e; e["ok"] = false; e["error"] = "internal error";
        httpJson(s, 500, e);
    }
    closesocket(s);
}

static void httpThreadMain() {
    Config cfg;
    { std::lock_guard<std::mutex> lk(g_cfgMtx); cfg = g_cfg; }
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if(ls == INVALID_SOCKET) { gw::logError("HTTP: socket() failed"); return; }
    int yes = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((u_short)cfg.webPort);
    if(bind(ls, (sockaddr*)&addr, sizeof(addr)) != 0) {
        gw::logError("HTTP: bind 127.0.0.1:" + std::to_string(cfg.webPort) +
                     " failed, error=" + std::to_string((unsigned long)WSAGetLastError()));
        closesocket(ls);
        return;
    }
    if(listen(ls, 16) != 0) {
        gw::logError("HTTP: listen failed");
        closesocket(ls);
        return;
    }
    g_listenSock = ls;
    gw::logInfo("Web UI listening on http://127.0.0.1:" + std::to_string(cfg.webPort) + "/");
    while(g_running) {
        sockaddr_in ca;
        int clen = sizeof(ca);
        SOCKET cs = accept(ls, (sockaddr*)&ca, &clen);
        if(cs == INVALID_SOCKET) {
            if(!g_running) break;
            Sleep(50);
            continue;
        }
        try {
            std::thread t(httpClientThread, cs);
            t.detach();
        } catch(...) {
            closesocket(cs);
        }
    }
    if(g_listenSock != INVALID_SOCKET) { closesocket(g_listenSock); g_listenSock = INVALID_SOCKET; }
    if(ls != INVALID_SOCKET) closesocket(ls);
}

// ---------------- main ----------------
static BOOL WINAPI ctrlHandler(DWORD type) {
    (void)type;
    g_running = false;
    return TRUE;
}

int main(int argc, char** argv) {
    g_exeDir = gw::exeDir();
    gw::ensureDir(gw::joinPath(g_exeDir, "logs"));
    gw::logInit(gw::joinPath(gw::joinPath(g_exeDir, "logs"), "gateway.log"));
    g_configPath = gw::joinPath(g_exeDir, "config.json");
    for(int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if((a == "--config" || a == "-c") && i + 1 < argc) {
            g_configPath = argv[++i];
        } else if(a == "--help" || a == "-h") {
            printf("Usage: UaGateway.exe [--config path]\n");
            return 0;
        }
    }
    loadConfig();
    gw::WsaInit wsa;
    if(!wsa.ok) {
        gw::logError("WSAStartup failed");
        return 1;
    }
    SetConsoleCtrlHandler(ctrlHandler, TRUE);
    std::thread ipcThread(ipcThreadMain);
    std::thread uaThread(uaThreadMain);
    std::thread httpThread(httpThreadMain);
    gw::logInfo("UaGateway started");
    while(g_running) Sleep(200);
    gw::logInfo("Shutting down...");
    json sd; sd["type"] = "shutdown";
    ipcWriteRaw(sd.dump());
    if(g_listenSock != INVALID_SOCKET) {
        closesocket(g_listenSock);
        g_listenSock = INVALID_SOCKET;
    }
    if(ipcThread.joinable()) ipcThread.join();
    if(uaThread.joinable()) uaThread.join();
    if(httpThread.joinable()) httpThread.join();
    {
        std::lock_guard<std::mutex> lk(g_ipcMtx);
        if(g_pipe != INVALID_HANDLE_VALUE) { CloseHandle(g_pipe); g_pipe = INVALID_HANDLE_VALUE; }
    }
    gw::logInfo("UaGateway stopped");
    return 0;
}
