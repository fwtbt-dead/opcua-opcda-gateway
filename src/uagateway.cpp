// UaGateway.exe - OPC UA client (remote) -> IPC -> LocalDaServer (OPC DA, localhost) + web UI + manager + Windows service.
#define _WIN32_WINNT 0x0501
#define WINVER 0x0501

#include "common.h"
#include "open62541.h"
#include "json.hpp"

#include <objbase.h>
#include <winsvc.h>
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
static std::string g_confDir;
static std::string g_logsDir;
static std::string g_configPath;
static bool g_managerMode = false;
static bool g_serviceMode = false;
static int g_httpPort = 8081;
static std::string g_serviceName;

// ---------------- model ----------------
struct TagDef {
    std::string daName;
    std::string uaNodeId;
    std::string daType;
    std::string access;
};

struct DaInfo {
    std::string displayName;
    std::string progId;
    std::string clsid;
    std::string vendor;
    DaInfo()
        : displayName("OpcDaGateway Local OPC DA Server"),
          progId("OpcDaGateway.LocalServer.1"),
          clsid("{7B3A2F10-9C4E-4D6B-A1E2-5F8C3D7E9B21}"),
          vendor("OpcDaGateway") {}
};

struct Config {
    bool legacy;
    std::string id;
    std::string name;
    std::string endpoint;
    std::string username;
    std::string password;
    int reconnectMs;
    int webPort;
    DaInfo da;
    std::string serviceName;
    std::string pipeName;
    std::string tagsFile;
    std::vector<TagDef> tags;
    Config() : legacy(false), id("default"), name("Default"),
               endpoint("opc.tcp://127.0.0.1:4840"),
               reconnectMs(5000), webPort(8082),
               tagsFile("tags.json") {
        serviceName = "OpcDaGateway_default";
        pipeName = "OpcDaGatewayIpc_default";
    }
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

// ---------------- small helpers ----------------
static std::string quoteArg(const std::string& s) {
    return "\"" + s + "\"";
}

static std::string clsidToBraced(const GUID& g) {
    char b[64];
    const unsigned char* p = (const unsigned char*)&g;
    snprintf(b, sizeof(b), "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
             (unsigned long)g.Data1, (unsigned)g.Data2, (unsigned)g.Data3,
             p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15]);
    return b;
}

static std::string newGuidBraced() {
    GUID g;
    HRESULT ci = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    HRESULT hr = CoCreateGuid(&g);
    if(SUCCEEDED(ci)) CoUninitialize();
    if(FAILED(hr)) {
        // Fallback: time/pid based pseudo-GUID (should not happen on Windows).
        std::string s = std::to_string((unsigned long long)gw::nowUnixMs()) + std::to_string((unsigned long)GetCurrentProcessId());
        unsigned long h = 5381;
        for(size_t i = 0; i < s.size(); i++) h = ((h << 5) + h) + (unsigned char)s[i];
        memset(&g, 0, sizeof(g));
        g.Data1 = h; g.Data2 = (unsigned short)(h >> 16); g.Data3 = (unsigned short)GetCurrentProcessId();
        for(int i = 0; i < 8; i++) g.Data4[i] = (unsigned char)(h >> (i % 4) * 8);
    }
    return clsidToBraced(g);
}

static bool isTokenChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static std::string slugify(const std::string& raw) {
    std::wstring w = gw::utf8ToWide(raw);
    std::string out;
    static const struct { wchar_t ch; const char* lat; } map[] = {
        {0x0410, "a"}, {0x0411, "b"}, {0x0412, "v"}, {0x0413, "g"}, {0x0414, "d"}, {0x0415, "e"}, {0x0401, "e"},
        {0x0416, "zh"}, {0x0417, "z"}, {0x0418, "i"}, {0x0419, "y"}, {0x041A, "k"}, {0x041B, "l"}, {0x041C, "m"},
        {0x041D, "n"}, {0x041E, "o"}, {0x041F, "p"}, {0x0420, "r"}, {0x0421, "s"}, {0x0422, "t"}, {0x0423, "u"},
        {0x0424, "f"}, {0x0425, "h"}, {0x0426, "ts"}, {0x0427, "ch"}, {0x0428, "sh"}, {0x0429, "sch"},
        {0x042A, ""}, {0x042B, "y"}, {0x042C, ""}, {0x042D, "e"}, {0x042E, "yu"}, {0x042F, "ya"}
    };
    for(size_t i = 0; i < w.size(); i++) {
        wchar_t ch = w[i];
        if(ch >= 0x0430 && ch <= 0x044F) ch = (wchar_t)(ch - 0x20); // lower -> upper for map lookup
        if(ch == 0x0451) ch = 0x0401;
        bool mapped = false;
        if(ch >= 0x0401 && ch <= 0x042F) {
            for(size_t k = 0; k < sizeof(map) / sizeof(map[0]); k++) {
                if(map[k].ch == ch) { out += map[k].lat; mapped = true; break; }
            }
        }
        if(mapped) continue;
        if(ch < 128) {
            char c = (char)ch;
            if(c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            if((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(c);
            else if(c == ' ' || c == '-' || c == '_' || c == '.') out.push_back('-');
        }
    }
    std::string clean;
    bool prevDash = false;
    for(size_t i = 0; i < out.size(); i++) {
        char c = out[i];
        if(c == '-') {
            if(!prevDash && !clean.empty()) { clean.push_back('-'); prevDash = true; }
        } else { clean.push_back(c); prevDash = false; }
    }
    while(!clean.empty() && clean[clean.size() - 1] == '-') clean.erase(clean.size() - 1);
    return clean;
}

static std::string safeId(const std::string& raw) {
    std::string s = slugify(raw);
    if(s.empty()) s = "bundle";
    if(s.size() > 40) s = s.substr(0, 40);
    for(size_t i = 0; i < s.size(); i++) if(!isTokenChar(s[i])) s[i] = '_';
    return s;
}

static std::string deriveProgIdToken(const std::string& displayName, const std::string& id) {
    std::string s = slugify(displayName);
    std::string out;
    for(size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(c);
        else if(c >= 'A' && c <= 'Z') out.push_back((char)(c - 'A' + 'a'));
        else if(c == '-') out.push_back('_');
    }
    if(out.empty()) {
        out = id;
        for(size_t i = 0; i < out.size(); i++) if(out[i] == '-') out[i] = '_';
    }
    if(out.empty()) out = "server";
    if(out[0] >= '0' && out[0] <= '9') out = "s" + out;
    return out;
}

static std::string serviceNameForId(const std::string& id) {
    std::string s = "OpcDaGateway_";
    for(size_t i = 0; i < id.size(); i++) {
        char c = id[i];
        if((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') s.push_back(c);
        else s.push_back('_');
    }
    if(s.size() > 200) s = s.substr(0, 200);
    return s;
}

static std::string pipeNameForId(const std::string& id) {
    std::string s = "OpcDaGatewayIpc_";
    for(size_t i = 0; i < id.size(); i++) {
        char c = id[i];
        if((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') s.push_back(c);
        else s.push_back('_');
    }
    if(s.size() > 200) s = s.substr(0, 200);
    return s;
}

// LocalDaServer appends "_s<session>" to its pipe name, because COM activates a
// separate LocalServer32 process in each Windows session (service session 0 vs
// interactive session 1+ on Vista/7/8/10). The gateway connects to all sessions.
static DWORD currentSessionId() {
    typedef BOOL (WINAPI *PFN_ProcessIdToSessionId)(DWORD, DWORD*);
    static PFN_ProcessIdToSessionId fn = NULL;
    static bool resolved = false;
    if(!resolved) {
        resolved = true;
        HMODULE k32 = GetModuleHandleA("kernel32.dll");
        if(k32) fn = (PFN_ProcessIdToSessionId)GetProcAddress(k32, "ProcessIdToSessionId");
    }
    DWORD sid = 0;
    if(fn && fn(GetCurrentProcessId(), &sid)) return sid;
    return 0;
}

static std::string sessionSuffix(DWORD sid) {
    return "_s" + std::to_string((unsigned long)sid);
}

// ---------------- JSON config ----------------
static std::vector<TagDef> parseTagsJson(const json& j) {
    std::vector<TagDef> out;
    const json* arr = nullptr;
    if(j.is_array()) arr = &j;
    else if(j.is_object() && j.contains("tags") && j["tags"].is_array()) arr = &j["tags"];
    if(!arr) return out;
    for(size_t i = 0; i < arr->size(); i++) {
        const json& t = (*arr)[i];
        if(!t.is_object()) continue;
        TagDef d;
        d.daName = t.value("daName", "");
        d.uaNodeId = t.value("uaNodeId", "");
        d.daType = t.value("daType", "auto");
        d.access = t.value("access", "RO");
        if(!d.daName.empty() && !d.uaNodeId.empty()) out.push_back(d);
    }
    return out;
}

static json tagsArrayJson(const std::vector<TagDef>& tags) {
    json arr = json::array();
    for(size_t i = 0; i < tags.size(); i++) {
        json t;
        t["daName"] = tags[i].daName;
        t["uaNodeId"] = tags[i].uaNodeId;
        t["daType"] = tags[i].daType.empty() ? "auto" : tags[i].daType;
        t["access"] = tags[i].access.empty() ? "RO" : tags[i].access;
        arr.push_back(t);
    }
    return arr;
}

static json tagsFileJson(const std::vector<TagDef>& tags) {
    json j;
    j["tags"] = tagsArrayJson(tags);
    return j;
}

static json bundleToJson(const Config& c) {
    json j;
    j["id"] = c.id;
    j["name"] = c.name;
    json ua;
    ua["endpoint"] = c.endpoint;
    ua["username"] = c.username;
    ua["password"] = c.password;
    ua["reconnectMs"] = c.reconnectMs;
    j["ua"] = ua;
    json da;
    da["displayName"] = c.da.displayName;
    da["progId"] = c.da.progId;
    da["clsid"] = c.da.clsid;
    da["vendor"] = c.da.vendor;
    j["da"] = da;
    j["webPort"] = c.webPort;
    j["serviceName"] = c.serviceName;
    j["pipeName"] = c.pipeName;
    j["tagsFile"] = c.tagsFile.empty() ? "tags.json" : c.tagsFile;
    return j;
}

static json legacyJson(const Config& c) {
    json j;
    j["endpoint"] = c.endpoint;
    j["username"] = c.username;
    j["password"] = c.password;
    j["reconnectMs"] = c.reconnectMs;
    j["webPort"] = c.webPort;
    j["tags"] = tagsArrayJson(c.tags);
    return j;
}

// Manager web port comes from conf\manager.json and is read once per process
// (changing it requires restarting the manager anyway).
static int managerUiPort() {
    static int cached = 0;
    if(cached) return cached;
    int port = 8081;
    std::string txt = gw::readTextFile(gw::joinPath(g_confDir, "manager.json"));
    if(!txt.empty()) {
        try {
            json j = json::parse(txt);
            port = j.value("managerPort", 8081);
        } catch(...) {}
    }
    if(port < 1 || port > 65535) port = 8081;
    cached = port;
    return cached;
}

static std::string managerUiUrl() {
    return "http://127.0.0.1:" + std::to_string(managerUiPort()) + "/";
}

static json configToUiJson(const Config& c) {
    json j = legacyJson(c);
    j["id"] = c.id;
    j["name"] = c.name;
    j["legacy"] = c.legacy;
    j["serviceName"] = c.serviceName;
    j["pipeName"] = c.pipeName;
    j["tagsFile"] = c.tagsFile;
    j["managerUrl"] = managerUiUrl();
    json da;
    da["displayName"] = c.da.displayName;
    da["progId"] = c.da.progId;
    da["clsid"] = c.da.clsid;
    da["vendor"] = c.da.vendor;
    j["da"] = da;
    return j;
}

static std::string tagsPathFor(const std::string& bundleJsonPath, const Config& c) {
    std::string f = c.tagsFile.empty() ? "tags.json" : c.tagsFile;
    return gw::joinPath(gw::dirName(bundleJsonPath), f);
}

static bool loadBundleFromFile(const std::string& path, Config& c, std::string* errOut = nullptr) {
    c = Config();
    std::string txt = gw::readTextFile(path);
    if(txt.empty()) {
        if(errOut) *errOut = "config file is empty or missing: " + path;
        return false;
    }
    try {
        json j = json::parse(txt);
        if(!j.is_object()) { if(errOut) *errOut = "config is not a JSON object"; return false; }
        bool modern = (j.contains("da") && j["da"].is_object()) || (j.contains("ua") && j["ua"].is_object());
        if(!modern) {
            c.legacy = true;
            c.endpoint = j.value("endpoint", c.endpoint);
            c.username = j.value("username", "");
            c.password = j.value("password", "");
            c.reconnectMs = j.value("reconnectMs", 5000);
            if(c.reconnectMs < 500) c.reconnectMs = 500;
            c.webPort = j.value("webPort", 8081);
            if(c.webPort < 1 || c.webPort > 65535) c.webPort = 8081;
            c.serviceName = "OpcDaGateway_default";
            c.pipeName = "OpcDaGatewayIpc";
            c.tags = parseTagsJson(j.contains("tags") ? j["tags"] : json::array());
            return true;
        }
        c.legacy = false;
        c.id = j.value("id", "default");
        if(c.id.empty()) c.id = "default";
        c.name = j.value("name", c.id);
        if(j.contains("ua") && j["ua"].is_object()) {
            const json& ua = j["ua"];
            c.endpoint = ua.value("endpoint", c.endpoint);
            c.username = ua.value("username", "");
            c.password = ua.value("password", "");
            c.reconnectMs = ua.value("reconnectMs", 5000);
        } else {
            c.endpoint = j.value("endpoint", c.endpoint);
            c.username = j.value("username", "");
            c.password = j.value("password", "");
            c.reconnectMs = j.value("reconnectMs", 5000);
        }
        if(c.reconnectMs < 500) c.reconnectMs = 500;
        if(j.contains("da") && j["da"].is_object()) {
            const json& da = j["da"];
            c.da.displayName = da.value("displayName", c.da.displayName);
            c.da.progId = da.value("progId", c.da.progId);
            c.da.clsid = da.value("clsid", c.da.clsid);
            c.da.vendor = da.value("vendor", c.da.vendor);
        }
        c.webPort = j.value("webPort", 8082);
        if(c.webPort < 1 || c.webPort > 65535) c.webPort = 8082;
        c.serviceName = j.value("serviceName", serviceNameForId(c.id));
        c.pipeName = j.value("pipeName", pipeNameForId(c.id));
        c.tagsFile = j.value("tagsFile", "tags.json");
        if(c.tagsFile.empty()) c.tagsFile = "tags.json";
        std::string tp = tagsPathFor(path, c);
        std::string ttxt = gw::readTextFile(tp);
        if(!ttxt.empty()) {
            try { c.tags = parseTagsJson(json::parse(ttxt)); }
            catch(...) { if(errOut) *errOut = "tags file parse error: " + tp; }
        } else if(j.contains("tags")) {
            c.tags = parseTagsJson(j["tags"]);
        }
        return true;
    } catch(const std::exception& ex) {
        if(errOut) *errOut = std::string("config parse error: ") + ex.what();
        return false;
    } catch(...) {
        if(errOut) *errOut = "config parse error";
        return false;
    }
}

static bool saveBundleConfig(const Config& c, const std::string& path) {
    if(c.legacy) return gw::writeTextFile(path, legacyJson(c).dump(2));
    bool ok1 = gw::writeTextFile(path, bundleToJson(c).dump(2));
    std::string tp = tagsPathFor(path, c);
    gw::ensureDir(gw::dirName(tp));
    bool ok2 = gw::writeTextFile(tp, tagsFileJson(c.tags).dump(2));
    return ok1 && ok2;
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

static std::string peekBundleId(const std::string& path) {
    try {
        std::string txt = gw::readTextFile(path);
        if(!txt.empty()) {
            json j = json::parse(txt);
            if(j.is_object() && j.contains("da") && j["da"].is_object()) {
                std::string id = j.value("id", "default");
                if(!id.empty()) return id;
            }
        }
    } catch(...) {}
    return "default";
}

static void loadConfig() {
    Config c;
    std::string err;
    if(!loadBundleFromFile(g_configPath, c, &err)) {
        gw::logWarn("Config load: " + err + " - using defaults");
    } else if(c.legacy) {
        gw::logInfo("Loaded legacy config: " + g_configPath);
    } else {
        gw::logInfo("Loaded bundle '" + c.id + "' (" + c.name + "), tags=" + std::to_string((unsigned long)c.tags.size()));
    }
    {
        std::lock_guard<std::mutex> lk(g_cfgMtx);
        g_cfg = c;
    }
    ensureStatesForConfig(c);
}

static bool saveConfig(const Config& c) {
    bool ok = saveBundleConfig(c, g_configPath);
    if(!ok) gw::logError("Failed to save config: " + g_configPath);
    return ok;
}

// ---------------- IPC client ----------------
struct IpcConn {
    HANDLE h;
    std::string pipeName;
    std::string rbuf;
    IpcConn() : h(INVALID_HANDLE_VALUE) {}
};
static std::mutex g_ipcMtx;
static std::vector<IpcConn> g_conns;
static PROCESS_INFORMATION g_daProc;
static bool g_daProcValid = false;

static bool ipcWriteRaw(const std::string& line) {
    std::lock_guard<std::mutex> lk(g_ipcMtx);
    if(g_conns.empty()) return false;
    std::string data = line + "\n";
    bool any = false;
    for(size_t i = 0; i < g_conns.size(); ) {
        HANDLE h = g_conns[i].h;
        bool ok = (h != INVALID_HANDLE_VALUE);
        size_t off = 0;
        while(ok && off < data.size()) {
            DWORD wr = 0;
            if(!WriteFile(h, data.data() + off, (DWORD)(data.size() - off), &wr, NULL) || wr == 0)
                ok = false;
            else
                off += wr;
        }
        if(!ok) {
            if(h != INVALID_HANDLE_VALUE) CloseHandle(h);
            g_conns.erase(g_conns.begin() + i);
            continue;
        }
        any = true;
        i++;
    }
    g_ipcConnected = !g_conns.empty();
    return any;
}

static bool ipcSendJson(const json& j) {
    return ipcWriteRaw(j.dump());
}

static bool ipcHasConn(const std::string& fullPipe) {
    std::lock_guard<std::mutex> lk(g_ipcMtx);
    for(size_t i = 0; i < g_conns.size(); i++)
        if(g_conns[i].pipeName == fullPipe && g_conns[i].h != INVALID_HANDLE_VALUE) return true;
    return false;
}

static bool ipcAddConn(const std::string& fullPipe, HANDLE h) {
    std::lock_guard<std::mutex> lk(g_ipcMtx);
    for(size_t i = 0; i < g_conns.size(); i++)
        if(g_conns[i].pipeName == fullPipe) return false;
    IpcConn c;
    c.h = h;
    c.pipeName = fullPipe;
    g_conns.push_back(c);
    g_ipcConnected = true;
    return true;
}

static void closeAllIpc() {
    std::lock_guard<std::mutex> lk(g_ipcMtx);
    for(size_t i = 0; i < g_conns.size(); i++)
        if(g_conns[i].h != INVALID_HANDLE_VALUE) CloseHandle(g_conns[i].h);
    g_conns.clear();
    g_ipcConnected = false;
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
    j["bundle"] = c.id;
    return j;
}

static void sendUaStatusIpc(bool connected) {
    json j;
    j["type"] = "status";
    j["uaConnected"] = connected;
    ipcSendJson(j);
}

// Returns true when this exact exe is registered as the LocalServer32 for the bundle CLSID
// in HKLM (even if the registration predates --config arguments; COM activation then starts
// the same DA server instance the gateway talks to, avoiding a split pipe/process).
static bool bundleComRegistered(const Config& c) {
    std::string exe = gw::joinPath(g_exeDir, "LocalDaServer.exe");
    std::string sub = "Software\\Classes\\CLSID\\" + c.da.clsid + "\\LocalServer32";
    HKEY k;
    if(RegOpenKeyExA(HKEY_LOCAL_MACHINE, sub.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    char data[MAX_PATH * 4 + 64];
    DWORD sz = sizeof(data), type = 0;
    LONG r = RegQueryValueExA(k, NULL, NULL, &type, (LPBYTE)data, &sz);
    RegCloseKey(k);
    if(r != ERROR_SUCCESS || sz == 0) return false;
    if(sz >= sizeof(data)) sz = sizeof(data) - 1;
    data[sz] = 0;
    std::string val = gw::toLower(std::string(data));
    std::string lowExe = gw::toLower(exe);
    return val.find(lowExe) != std::string::npos;
}

static bool activateComServer(const Config& c) {
    CLSID clsid;
    std::wstring w = gw::utf8ToWide(c.da.clsid);
    if(FAILED(CLSIDFromString(w.c_str(), &clsid))) return false;
    IUnknown* p = NULL;
    HRESULT hr = CoCreateInstance(clsid, NULL, CLSCTX_LOCAL_SERVER, IID_IUnknown, (void**)&p);
    if(SUCCEEDED(hr) && p) {
        p->Release();
        gw::logInfo("Activated LocalDaServer via COM SCM for CLSID " + c.da.clsid);
        return true;
    }
    return false;
}

static void spawnLocalDaIfNeeded(const Config& cfg) {
    if(g_daProcValid) {
        DWORD ec = 0;
        if(GetExitCodeProcess(g_daProc.hProcess, &ec) && ec == STILL_ACTIVE) return;
        CloseHandle(g_daProc.hProcess);
        g_daProcValid = false;
    }
    // If COM registration exists, let SCM launch the DA server so that OPC clients
    // (e.g. Matrikon) activating the same CLSID share this exact server process.
    if(bundleComRegistered(cfg) && activateComServer(cfg)) return;
    std::string exe = gw::joinPath(g_exeDir, "LocalDaServer.exe");
    std::string cmd = quoteArg(exe) + " --config " + quoteArg(g_configPath);
    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    std::vector<char> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back('\0');
    if(CreateProcessA(exe.c_str(), &cmdBuf[0], NULL, NULL, FALSE, CREATE_NO_WINDOW,
                      NULL, g_exeDir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        g_daProc = pi;
        g_daProcValid = true;
        gw::logInfo("Started LocalDaServer.exe pid=" + std::to_string((unsigned long)pi.dwProcessId) +
                    " config=" + g_configPath);
    } else {
        gw::logWarn("Failed to start LocalDaServer.exe, error=" + std::to_string((unsigned long)GetLastError()));
    }
}

static void stopLocalDaProcess() {
    if(g_daProcValid) {
        if(WaitForSingleObject(g_daProc.hProcess, 2500) != WAIT_OBJECT_0) {
            gw::logWarn("LocalDaServer did not exit after shutdown, terminating");
            TerminateProcess(g_daProc.hProcess, 0);
            WaitForSingleObject(g_daProc.hProcess, 1000);
        }
        CloseHandle(g_daProc.hProcess);
        g_daProcValid = false;
    }
}

static void ipcThreadMain() {
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    ULONGLONG lastSpawnTry = 0;
    ULONGLONG lastRegChk = 0;
    ULONGLONG lastScan = 0;
    DWORD ownSid = currentSessionId();
    while(g_running) {
        Config cfg;
        { std::lock_guard<std::mutex> lk(g_cfgMtx); cfg = g_cfg; }
        ULONGLONG now = GetTickCount();
        if(now - lastScan > 600) {
            lastScan = now;
            // Try the legacy/base pipe plus one pipe per Windows session (0..15).
            // COM activates a separate LocalDaServer in each session; the gateway
            // broadcasts updates to every session so interactive OPC clients see them.
            std::vector<std::string> candidates;
            candidates.push_back(gw::pipeFullPath(cfg.pipeName));
            for(DWORD sid = 0; sid <= 15; sid++)
                candidates.push_back(gw::pipeFullPath(cfg.pipeName + sessionSuffix(sid)));
            for(size_t i = 0; i < candidates.size(); i++) {
                if(ipcHasConn(candidates[i])) continue;
                HANDLE h = CreateFileA(candidates[i].c_str(), GENERIC_READ | GENERIC_WRITE, 0, NULL,
                                       OPEN_EXISTING, 0, NULL);
                if(h == INVALID_HANDLE_VALUE) continue;
                if(!ipcAddConn(candidates[i], h)) { CloseHandle(h); continue; }
                gw::logInfo("Connected to LocalDaServer IPC pipe " + candidates[i]);
                json hello; hello["type"] = "hello"; hello["version"] = 1; hello["bundle"] = cfg.id;
                ipcSendJson(hello);
                ipcSendJson(makeSetConfigJson());
                sendUaStatusIpc(g_uaConnected.load());
            }
            if(!g_serviceMode) {
                // In console mode start/activate a DA server in our own session if none.
                std::string ownPipe = gw::pipeFullPath(cfg.pipeName + sessionSuffix(ownSid));
                std::string basePipe = gw::pipeFullPath(cfg.pipeName);
                if(!ipcHasConn(ownPipe) && !ipcHasConn(basePipe)) {
                    if(now - lastSpawnTry > 2500) {
                        lastSpawnTry = now;
                        spawnLocalDaIfNeeded(cfg);
                    }
                }
                // If our manually spawned child is later registered for COM, restart it via SCM
                // so COM clients and the gateway share one canonical DA server process.
                if(g_daProcValid && now - lastRegChk > 2000) {
                    lastRegChk = now;
                    if(bundleComRegistered(cfg)) {
                        gw::logInfo("COM registration appeared for bundle; switching LocalDaServer to SCM activation");
                        json sd; sd["type"] = "shutdown";
                        ipcSendJson(sd);
                        Sleep(100);
                        closeAllIpc();
                        stopLocalDaProcess();
                    }
                }
            }
        }
        // Read responses from every connected DA server.
        {
            std::lock_guard<std::mutex> lk(g_ipcMtx);
            for(size_t i = 0; i < g_conns.size(); ) {
                IpcConn& c = g_conns[i];
                DWORD avail = 0;
                if(c.h == INVALID_HANDLE_VALUE || !PeekNamedPipe(c.h, NULL, 0, NULL, &avail, NULL)) {
                    if(c.h != INVALID_HANDLE_VALUE) CloseHandle(c.h);
                    g_conns.erase(g_conns.begin() + i);
                    continue;
                }
                if(avail == 0) { i++; continue; }
                char tmp[8192];
                DWORD want = avail > (DWORD)sizeof(tmp) ? (DWORD)sizeof(tmp) : avail;
                DWORD rd = 0;
                if(!ReadFile(c.h, tmp, want, &rd, NULL) || rd == 0) {
                    CloseHandle(c.h);
                    g_conns.erase(g_conns.begin() + i);
                    continue;
                }
                c.rbuf.append(tmp, rd);
                size_t nl;
                while((nl = c.rbuf.find('\n')) != std::string::npos) {
                    std::string line = c.rbuf.substr(0, nl);
                    if(!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);
                    c.rbuf.erase(0, nl + 1);
                    if(line.empty()) continue;
                    try {
                        json j = json::parse(line);
                        std::string type = j.value("type", "");
                        if(type == "ack" && j.contains("op")) {
                            gw::logInfo("LocalDaServer ack: " + j.value("op", std::string("")));
                        } else if(type == "hello_ack") {
                            gw::logInfo("LocalDaServer hello_ack: server=" + j.value("server", std::string("")) +
                                        " pid=" + std::to_string(j.value("pid", 0UL)));
                        }
                    } catch(...) {}
                }
                i++;
            }
            g_ipcConnected = !g_conns.empty();
        }
        Sleep(20);
    }
    if(!g_managerMode) {
        json sd; sd["type"] = "shutdown";
        ipcWriteRaw(sd.dump());
        Sleep(150);
    }
    closeAllIpc();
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

// ---------------- HTTP helpers ----------------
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
    if(path == "/" || path == "/index.html") {
        name = g_managerMode ? "manager.html" : "index.html";
        ctype = "text/html; charset=utf-8";
    } else if(path == "/manager.html") {
        name = "manager.html"; ctype = "text/html; charset=utf-8";
    } else if(path == "/app.js") {
        name = "app.js"; ctype = "text/javascript; charset=utf-8";
    } else if(path == "/manager.js") {
        name = "manager.js"; ctype = "text/javascript; charset=utf-8";
    } else if(path == "/common.js") {
        name = "common.js"; ctype = "text/javascript; charset=utf-8";
    } else if(path == "/style.css") {
        name = "style.css"; ctype = "text/css; charset=utf-8";
    } else if(path == "/favicon.ico") {
        httpReply(s, 204, "image/x-icon", ""); return;
    } else {
        httpReply(s, 404, "text/plain; charset=utf-8", "Not found"); return;
    }
    std::string data = gw::readTextFile(gw::joinPath(gw::joinPath(g_exeDir, "web"), name));
    if(data.empty()) { httpReply(s, 404, "text/plain; charset=utf-8", "File not found: web\\" + name); return; }
    httpReply(s, 200, ctype, data);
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

static std::map<std::string, std::string> parseQuery(const std::string& q) {
    std::map<std::string, std::string> m;
    size_t pos = 0;
    while(pos < q.size()) {
        size_t amp = q.find('&', pos);
        std::string part = (amp == std::string::npos) ? q.substr(pos) : q.substr(pos, amp - pos);
        size_t eq = part.find('=');
        if(eq != std::string::npos) m[urlDecode(part.substr(0, eq))] = urlDecode(part.substr(eq + 1));
        else if(!part.empty()) m[urlDecode(part)] = "";
        if(amp == std::string::npos) break;
        pos = amp + 1;
    }
    return m;
}

// Local HTTP request to another localhost port (used by manager to query/stop bundle processes).
static bool httpLocalRequest(int port, const std::string& method, const std::string& path,
                             const std::string& body, int timeoutMs, int& status, std::string& respBody) {
    status = 0;
    respBody.clear();
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if(s == INVALID_SOCKET) return false;
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((u_short)port);
    int rc = connect(s, (sockaddr*)&addr, sizeof(addr));
    if(rc != 0) {
        int err = WSAGetLastError();
        if(err != WSAEWOULDBLOCK) { closesocket(s); return false; }
        fd_set wfds;
        FD_ZERO(&wfds); FD_SET(s, &wfds);
        timeval tv;
        tv.tv_sec = timeoutMs / 1000;
        tv.tv_usec = (timeoutMs % 1000) * 1000;
        int sel = select((int)s + 1, NULL, &wfds, NULL, &tv);
        if(sel <= 0) { closesocket(s); return false; }
        int soerr = 0; int slen = sizeof(soerr);
        getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&soerr, &slen);
        if(soerr != 0) { closesocket(s); return false; }
    }
    nb = 0;
    ioctlsocket(s, FIONBIO, &nb);
    DWORD to = (DWORD)timeoutMs;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&to, sizeof(to));
    std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port) +
                      "\r\nConnection: close\r\n";
    if(!body.empty()) {
        req += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    }
    req += "\r\n" + body;
    sendAll(s, req);
    std::string raw;
    char buf[8192];
    for(;;) {
        int n = recv(s, buf, sizeof(buf), 0);
        if(n <= 0) break;
        raw.append(buf, n);
    }
    closesocket(s);
    size_t he = raw.find("\r\n\r\n");
    if(he == std::string::npos) return false;
    size_t sp1 = raw.find(' ');
    if(sp1 != std::string::npos) status = atoi(raw.c_str() + sp1 + 1);
    respBody = raw.substr(he + 4);
    return status > 0;
}

static bool probeBundleStatus(int port, int timeoutMs, json& outStatus) {
    int st = 0;
    std::string resp;
    if(!httpLocalRequest(port, "GET", "/api/status", "", timeoutMs, st, resp)) return false;
    if(st != 200) return false;
    json j = json::parse(resp, nullptr, false);
    if(j.is_discarded() || !j.is_object()) return false;
    outStatus = j;
    return true;
}

// ---------------- Windows service helpers ----------------
static std::string winErrText(DWORD e) {
    char b[64];
    snprintf(b, sizeof(b), "код %lu", (unsigned long)e);
    if(e == ERROR_ACCESS_DENIED) return std::string("отказано в доступе (требуются права администратора) [") + b + "]";
    return b;
}

static bool isAdminUser() {
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if(!scm) return false;
    CloseServiceHandle(scm);
    return true;
}

static bool svcQueryState(const std::string& name, bool& exists, DWORD& state, std::string& err) {
    exists = false; state = 0; err.clear();
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if(!scm) { err = winErrText(GetLastError()); return false; }
    SC_HANDLE h = OpenServiceW(scm, gw::utf8ToWide(name).c_str(), SERVICE_QUERY_STATUS);
    if(!h) {
        DWORD e = GetLastError();
        CloseServiceHandle(scm);
        if(e == ERROR_SERVICE_DOES_NOT_EXIST) { exists = false; return true; }
        err = winErrText(e);
        return false;
    }
    SERVICE_STATUS ss;
    memset(&ss, 0, sizeof(ss));
    BOOL ok = QueryServiceStatus(h, &ss);
    if(!ok) {
        err = winErrText(GetLastError());
        CloseServiceHandle(h);
        CloseServiceHandle(scm);
        return false;
    }
    exists = true;
    state = ss.dwCurrentState;
    CloseServiceHandle(h);
    CloseServiceHandle(scm);
    return true;
}

static std::string svcStateName(bool exists, DWORD state) {
    if(!exists) return "not_installed";
    switch(state) {
        case SERVICE_STOPPED: return "stopped";
        case SERVICE_START_PENDING: return "start_pending";
        case SERVICE_STOP_PENDING: return "stop_pending";
        case SERVICE_RUNNING: return "running";
        case SERVICE_CONTINUE_PENDING: return "continue_pending";
        case SERVICE_PAUSE_PENDING: return "pause_pending";
        case SERVICE_PAUSED: return "paused";
        default: return "unknown";
    }
}

static bool svcInstall(const std::string& name, const std::string& displayName,
                       const std::string& description, const std::string& binPath,
                       bool autoStart, std::string& err) {
    err.clear();
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if(!scm) { err = "OpenSCManager: " + winErrText(GetLastError()); return false; }
    std::wstring wname = gw::utf8ToWide(name);
    std::wstring wdisp = gw::utf8ToWide(displayName);
    std::wstring wbin = gw::utf8ToWide(binPath);
    SC_HANDLE h = CreateServiceW(scm, wname.c_str(), wdisp.c_str(), SERVICE_ALL_ACCESS,
                                 SERVICE_WIN32_OWN_PROCESS,
                                 autoStart ? SERVICE_AUTO_START : SERVICE_DEMAND_START,
                                 SERVICE_ERROR_NORMAL, wbin.c_str(), NULL, NULL, NULL, NULL, NULL);
    if(!h) {
        DWORD e = GetLastError();
        CloseServiceHandle(scm);
        if(e == ERROR_SERVICE_EXISTS) err = "Служба уже установлена (" + name + ")";
        else err = "CreateService: " + winErrText(e);
        return false;
    }
    if(!description.empty()) {
        SERVICE_DESCRIPTIONW sd;
        std::wstring wdesc = gw::utf8ToWide(description);
        sd.lpDescription = (LPWSTR)wdesc.c_str();
        ChangeServiceConfig2W(h, SERVICE_CONFIG_DESCRIPTION, &sd);
    }
    CloseServiceHandle(h);
    CloseServiceHandle(scm);
    return true;
}

static bool svcDelete(const std::string& name, std::string& err) {
    err.clear();
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if(!scm) { err = "OpenSCManager: " + winErrText(GetLastError()); return false; }
    SC_HANDLE h = OpenServiceW(scm, gw::utf8ToWide(name).c_str(), DELETE | SERVICE_STOP | SERVICE_QUERY_STATUS);
    if(!h) {
        DWORD e = GetLastError();
        CloseServiceHandle(scm);
        if(e == ERROR_SERVICE_DOES_NOT_EXIST) { err = "Служба не установлена"; return false; }
        err = "OpenService: " + winErrText(e);
        return false;
    }
    SERVICE_STATUS ss;
    memset(&ss, 0, sizeof(ss));
    if(QueryServiceStatus(h, &ss) && ss.dwCurrentState != SERVICE_STOPPED) {
        ControlService(h, SERVICE_CONTROL_STOP, &ss);
        for(int i = 0; i < 50; i++) {
            Sleep(200);
            if(!QueryServiceStatus(h, &ss)) break;
            if(ss.dwCurrentState == SERVICE_STOPPED) break;
        }
    }
    BOOL ok = DeleteService(h);
    DWORD e = GetLastError();
    CloseServiceHandle(h);
    CloseServiceHandle(scm);
    if(!ok && e != ERROR_SERVICE_MARKED_FOR_DELETE) { err = "DeleteService: " + winErrText(e); return false; }
    return true;
}

static bool svcStart(const std::string& name, std::string& err) {
    err.clear();
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if(!scm) { err = "OpenSCManager: " + winErrText(GetLastError()); return false; }
    SC_HANDLE h = OpenServiceW(scm, gw::utf8ToWide(name).c_str(), SERVICE_START | SERVICE_QUERY_STATUS);
    if(!h) {
        DWORD e = GetLastError();
        CloseServiceHandle(scm);
        err = (e == ERROR_SERVICE_DOES_NOT_EXIST) ? "Служба не установлена" : ("OpenService: " + winErrText(e));
        return false;
    }
    BOOL ok = StartServiceW(h, 0, NULL);
    DWORD e = GetLastError();
    CloseServiceHandle(h);
    CloseServiceHandle(scm);
    if(!ok && e != ERROR_SERVICE_ALREADY_RUNNING) { err = "StartService: " + winErrText(e); return false; }
    return true;
}

static bool svcStop(const std::string& name, std::string& err) {
    err.clear();
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if(!scm) { err = "OpenSCManager: " + winErrText(GetLastError()); return false; }
    SC_HANDLE h = OpenServiceW(scm, gw::utf8ToWide(name).c_str(), SERVICE_STOP | SERVICE_QUERY_STATUS);
    if(!h) {
        DWORD e = GetLastError();
        CloseServiceHandle(scm);
        err = (e == ERROR_SERVICE_DOES_NOT_EXIST) ? "Служба не установлена" : ("OpenService: " + winErrText(e));
        return false;
    }
    SERVICE_STATUS ss;
    memset(&ss, 0, sizeof(ss));
    BOOL ok = ControlService(h, SERVICE_CONTROL_STOP, &ss);
    DWORD e = GetLastError();
    if(!ok && e != ERROR_SERVICE_NOT_ACTIVE) {
        CloseServiceHandle(h);
        CloseServiceHandle(scm);
        err = "ControlService: " + winErrText(e);
        return false;
    }
    bool stopped = (e == ERROR_SERVICE_NOT_ACTIVE);
    for(int i = 0; i < 60 && !stopped; i++) {
        Sleep(200);
        if(!QueryServiceStatus(h, &ss)) break;
        if(ss.dwCurrentState == SERVICE_STOPPED) { stopped = true; break; }
    }
    CloseServiceHandle(h);
    CloseServiceHandle(scm);
    if(!stopped) { err = "Служба не остановилась за отведённое время"; return false; }
    return true;
}

// ---------------- manager: bundles on disk ----------------
struct BundleDir {
    std::string id;
    std::string jsonPath;
    Config cfg;
};

static std::vector<BundleDir> scanBundles() {
    std::vector<BundleDir> out;
    std::vector<std::string> dirs = gw::listSubDirs(g_confDir);
    for(size_t i = 0; i < dirs.size(); i++) {
        std::string jp = gw::joinPath(gw::joinPath(g_confDir, dirs[i]), "bundle.json");
        Config c;
        std::string err;
        if(!loadBundleFromFile(jp, c, &err)) continue;
        BundleDir b;
        b.id = dirs[i];
        b.jsonPath = jp;
        b.cfg = c;
        out.push_back(b);
    }
    std::sort(out.begin(), out.end(), [](const BundleDir& a, const BundleDir& b) { return a.id < b.id; });
    return out;
}

static int nextFreePort(const std::vector<BundleDir>& bundles) {
    for(int p = 8082; p < 65000; p++) {
        if(p == g_httpPort) continue;
        bool used = false;
        for(size_t i = 0; i < bundles.size(); i++) if(bundles[i].cfg.webPort == p) { used = true; break; }
        if(!used) return p;
    }
    return 8082;
}

static void migrateLegacyIfNeeded() {
    std::vector<BundleDir> bundles = scanBundles();
    if(!bundles.empty()) return;
    std::string legacyPath = gw::joinPath(g_exeDir, "config.json");
    if(GetFileAttributesA(legacyPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        Config c;
        if(loadBundleFromFile(legacyPath, c, NULL) && c.legacy) {
            c.legacy = false;
            c.id = "default";
            c.name = "Default";
            c.serviceName = serviceNameForId(c.id);
            c.pipeName = "OpcDaGatewayIpc";
            c.tagsFile = "tags.json";
            c.da = DaInfo();
            // Old single-server configs used webPort 8081, which is now the manager.
            // Move the migrated bundle to the next free bundle port (8082).
            if(c.webPort == g_httpPort || c.webPort < 1 || c.webPort > 65535)
                c.webPort = nextFreePort(bundles);
            std::string dir = gw::joinPath(g_confDir, c.id);
            gw::ensureDir(dir);
            std::string jp = gw::joinPath(dir, "bundle.json");
            if(saveBundleConfig(c, jp))
                gw::logInfo("Migrated legacy config.json into conf\\default\\bundle.json (+ tags.json)");
            else
                gw::logWarn("Failed to migrate legacy config.json");
            return;
        }
    }
    // Fresh install: create the default bundle right away so web UI/manager has something to manage.
    gw::logInfo("Creating default bundle 'default' (web port 8082)");
    Config c;
    c.legacy = false;
    c.id = "default";
    c.name = "Default";
    c.webPort = 8082;
    c.serviceName = "OpcDaGateway_default";
    c.pipeName = "OpcDaGatewayIpc";
    c.tagsFile = "tags.json";
    std::string dir = gw::joinPath(g_confDir, c.id);
    gw::ensureDir(dir);
    std::string jp = gw::joinPath(dir, "bundle.json");
    if(saveBundleConfig(c, jp))
        gw::logInfo("Created default bundle conf\\default\\bundle.json (+ tags.json)");
    else
        gw::logWarn("Failed to create default bundle");
}

static json comToolAction(const std::string& jsonPath, bool reg, const std::string& action) {
    std::string exe = gw::joinPath(g_exeDir, "LocalDaServer.exe");
    std::string cmd = quoteArg(exe) + (reg ? " /regserver" : " /unregserver") + " --config " + quoteArg(jsonPath);
    std::string out;
    DWORD ec = 1;
    bool ran = gw::runProcessCapture(cmd, g_exeDir, out, ec, 12000);
    json r;
    bool ok = ran && ec == 0;
    r["ok"] = ok;
    r["output"] = gw::trim(out);
    r["exitCode"] = (int)ec;
    if(!ok) r["error"] = r["output"].empty() ? (std::string("LocalDaServer ") + action + " failed, code " + std::to_string((long)ec)) : std::string(r["output"]);
    return r;
}

static bool comIsRegistered(const std::string& clsid, const std::string& jsonPath) {
    std::string exe = gw::joinPath(g_exeDir, "LocalDaServer.exe");
    std::string expected = quoteArg(exe) + " --config " + quoteArg(jsonPath);
    std::string sub = "Software\\Classes\\CLSID\\" + clsid + "\\LocalServer32";
    HKEY k;
    if(RegOpenKeyExA(HKEY_LOCAL_MACHINE, sub.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    char data[MAX_PATH * 4 + 1024];
    DWORD sz = sizeof(data), type = 0;
    LONG r = RegQueryValueExA(k, NULL, NULL, &type, (LPBYTE)data, &sz);
    RegCloseKey(k);
    if(r != ERROR_SUCCESS || sz == 0) return false;
    if(sz >= sizeof(data)) sz = sizeof(data) - 1;
    data[sz] = 0;
    return _stricmp(data, expected.c_str()) == 0;
}

// Spawned bundle processes tracked by manager (when service is not used).
struct TrackedProc {
    HANDLE hProcess;
    DWORD pid;
    int port;
    std::string id;
};
static std::mutex g_procMtx;
static std::map<std::string, TrackedProc> g_children;

static bool spawnBundleProcess(const BundleDir& b, std::string& err) {
    err.clear();
    if(g_children.find(b.id) != g_children.end()) {
        TrackedProc& tp = g_children[b.id];
        DWORD ec = 0;
        if(GetExitCodeProcess(tp.hProcess, &ec) && ec == STILL_ACTIVE) return true;
        CloseHandle(tp.hProcess);
        g_children.erase(b.id);
    }
    std::string exe = gw::joinPath(g_exeDir, "UaGateway.exe");
    std::string cmd = quoteArg(exe) + " --config " + quoteArg(b.jsonPath);
    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    std::vector<char> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back('\0');
    if(!CreateProcessA(exe.c_str(), &cmdBuf[0], NULL, NULL, FALSE, CREATE_NO_WINDOW,
                       NULL, g_exeDir.c_str(), &si, &pi)) {
        err = "CreateProcess: " + winErrText(GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    TrackedProc tp;
    tp.hProcess = pi.hProcess;
    tp.pid = pi.dwProcessId;
    tp.port = b.cfg.webPort;
    tp.id = b.id;
    std::lock_guard<std::mutex> lk(g_procMtx);
    g_children[b.id] = tp;
    gw::logInfo("Manager started bundle '" + b.id + "' pid=" + std::to_string((unsigned long)pi.dwProcessId));
    return true;
}

static bool stopBundleProcess(const BundleDir& b, std::string& err) {
    err.clear();
    json st;
    bool running = probeBundleStatus(b.cfg.webPort, 500, st) &&
                   st.contains("bundle") && st["bundle"].is_object() &&
                   st["bundle"].value("id", std::string("")) == b.id;
    if(!running) return true;
    int dummyStatus = 0;
    std::string dummyResp;
    httpLocalRequest(b.cfg.webPort, "POST", "/api/shutdown", "{}", 1000, dummyStatus, dummyResp);
    for(int i = 0; i < 30; i++) {
        Sleep(100);
        if(!probeBundleStatus(b.cfg.webPort, 200, st)) { running = false; break; }
    }
    if(running) {
        DWORD pid = 0;
        if(st.contains("pid") && st["pid"].is_number()) pid = st.value("pid", 0UL);
        HANDLE h = NULL;
        {
            std::lock_guard<std::mutex> lk(g_procMtx);
            std::map<std::string, TrackedProc>::iterator it = g_children.find(b.id);
            if(it != g_children.end()) { h = it->second.hProcess; }
        }
        if(h) {
            TerminateProcess(h, 0);
            WaitForSingleObject(h, 1500);
        } else if(pid != 0) {
            HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            if(hp) { TerminateProcess(hp, 0); CloseHandle(hp); }
        }
        Sleep(200);
        if(probeBundleStatus(b.cfg.webPort, 200, st)) {
            err = "Не удалось остановить процесс связки (порт " + std::to_string(b.cfg.webPort) + ")";
            return false;
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_procMtx);
        std::map<std::string, TrackedProc>::iterator it = g_children.find(b.id);
        if(it != g_children.end()) {
            if(it->second.hProcess) CloseHandle(it->second.hProcess);
            g_children.erase(it);
        }
    }
    return true;
}

static void stopAllTrackedChildren() {
    std::vector<TrackedProc> list;
    {
        std::lock_guard<std::mutex> lk(g_procMtx);
        for(std::map<std::string, TrackedProc>::iterator it = g_children.begin(); it != g_children.end(); ++it)
            list.push_back(it->second);
    }
    for(size_t i = 0; i < list.size(); i++) {
        int dummyStatus = 0;
        std::string dummyResp;
        httpLocalRequest(list[i].port, "POST", "/api/shutdown", "{}", 800, dummyStatus, dummyResp);
    }
    for(int i = 0; i < 20 && !list.empty(); i++) {
        Sleep(100);
        bool any = false;
        for(size_t k = 0; k < list.size(); k++) {
            if(WaitForSingleObject(list[k].hProcess, 0) == WAIT_OBJECT_0) continue;
            any = true;
        }
        if(!any) break;
    }
    for(size_t i = 0; i < list.size(); i++) {
        if(WaitForSingleObject(list[i].hProcess, 0) != WAIT_OBJECT_0) {
            TerminateProcess(list[i].hProcess, 0);
            WaitForSingleObject(list[i].hProcess, 500);
        }
        CloseHandle(list[i].hProcess);
    }
    std::lock_guard<std::mutex> lk(g_procMtx);
    g_children.clear();
}

static json managerBundleEntry(const BundleDir& b) {
    json j;
    j["id"] = b.id;
    j["name"] = b.cfg.name;
    j["endpoint"] = b.cfg.endpoint;
    j["username"] = b.cfg.username;
    j["reconnectMs"] = b.cfg.reconnectMs;
    j["webPort"] = b.cfg.webPort;
    j["serviceName"] = b.cfg.serviceName;
    j["pipeName"] = b.cfg.pipeName;
    j["tagsCount"] = (int)b.cfg.tags.size();
    j["configPath"] = b.jsonPath;
    j["confDir"] = gw::joinPath(g_confDir, b.id);
    j["logsDir"] = gw::joinPath(g_logsDir, b.id);
    json da;
    da["displayName"] = b.cfg.da.displayName;
    da["progId"] = b.cfg.da.progId;
    da["clsid"] = b.cfg.da.clsid;
    da["vendor"] = b.cfg.da.vendor;
    j["da"] = da;

    bool svcExists = false; DWORD svcState = 0; std::string svcErr;
    svcQueryState(b.cfg.serviceName, svcExists, svcState, svcErr);
    j["serviceInstalled"] = svcExists;
    j["serviceState"] = svcStateName(svcExists, svcState);
    j["serviceRunning"] = (svcExists && svcState == SERVICE_RUNNING);
    if(!svcErr.empty()) j["serviceError"] = svcErr;

    j["comRegistered"] = comIsRegistered(b.cfg.da.clsid, b.jsonPath);

    json st;
    bool running = probeBundleStatus(b.cfg.webPort, 300, st) &&
                   st.contains("bundle") && st["bundle"].is_object() &&
                   st["bundle"].value("id", std::string("")) == b.id;
    j["running"] = running;
    if(running) {
        j["pid"] = st.value("pid", 0UL);
        j["uaState"] = st.value("uaState", std::string("unknown"));
        j["uaMessage"] = st.value("uaMessage", std::string(""));
        j["uaConnected"] = st.value("uaConnected", false);
        j["daConnected"] = st.value("daConnected", false);
        json tags = st.contains("tags") && st["tags"].is_array() ? st["tags"] : json::array();
        int good = 0, bad = 0;
        for(size_t i = 0; i < tags.size(); i++) {
            if(tags[i].value("quality", 0) >= 192) good++;
            else bad++;
        }
        j["goodTags"] = good;
        j["badTags"] = bad;
    }
    return j;
}

static json managerStatusJson() {
    std::vector<BundleDir> bundles = scanBundles();
    json arr = json::array();
    for(size_t i = 0; i < bundles.size(); i++) arr.push_back(managerBundleEntry(bundles[i]));
    json j;
    j["ok"] = true;
    j["manager"] = true;
    j["isAdmin"] = isAdminUser();
    j["managerPort"] = g_httpPort;
    j["exeDir"] = g_exeDir;
    j["confDir"] = g_confDir;
    j["logsDir"] = g_logsDir;
    j["webUrl"] = "http://127.0.0.1:" + std::to_string(g_httpPort) + "/";
    j["bundles"] = arr;
    return j;
}

static bool findBundleDir(const std::string& id, BundleDir& out) {
    if(id.empty()) return false;
    for(size_t i = 0; i < id.size(); i++) {
        char c = id[i];
        if(!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    std::string jp = gw::joinPath(gw::joinPath(g_confDir, id), "bundle.json");
    Config c;
    if(!loadBundleFromFile(jp, c, NULL)) return false;
    out.id = id;
    out.jsonPath = jp;
    out.cfg = c;
    return true;
}

static json managerUpsertBundle(const json& j) {
    json res;
    bool edit = false;
    std::string id = gw::trim(j.value("id", ""));
    BundleDir existing;
    std::vector<BundleDir> bundles = scanBundles();
    if(!id.empty() && findBundleDir(id, existing)) edit = true;
    if(edit && existing.cfg.legacy) {
        res["ok"] = false;
        res["error"] = "Связка в старом формате config.json — миграция выполняется менеджером автоматически только для config.json в папке программы";
        return res;
    }
    Config c;
    if(edit) {
        c = existing.cfg;
    } else {
        // create: generate id/clsid/progId/service/pipe/port
        std::string nm = gw::trim(j.value("name", ""));
        if(nm.empty() && j.contains("da") && j["da"].is_object()) nm = gw::trim(j["da"].value("displayName", ""));
        if(nm.empty()) { res["ok"] = false; res["error"] = "Укажите название связки"; return res; }
        std::string base = safeId(nm);
        std::string tryId = base;
        int suffix = 2;
        std::set<std::string> usedIds, usedProg, usedSvc, usedPipe;
        for(size_t i = 0; i < bundles.size(); i++) {
            usedIds.insert(bundles[i].id);
            usedProg.insert(gw::toLower(bundles[i].cfg.da.progId));
            usedSvc.insert(gw::toLower(bundles[i].cfg.serviceName));
            usedPipe.insert(gw::toLower(bundles[i].cfg.pipeName));
        }
        while(usedIds.find(tryId) != usedIds.end()) {
            tryId = base + "_" + std::to_string(suffix);
            suffix++;
        }
        id = tryId;
        c = Config();
        c.id = id;
        c.legacy = false;
        c.da.clsid = newGuidBraced();
        std::string daName = (j.contains("da") && j["da"].is_object()) ? gw::trim(j["da"].value("displayName", "")) : std::string();
        if(daName.empty()) daName = nm;
        c.da.displayName = daName;
        std::string token = deriveProgIdToken(daName, id);
        std::string prog = "OpcDaGateway." + token + ".1";
        int psuf = 2;
        while(usedProg.find(gw::toLower(prog)) != usedProg.end()) {
            prog = "OpcDaGateway." + token + std::to_string(psuf) + ".1";
            psuf++;
        }
        c.da.progId = prog;
        c.da.vendor = "OpcDaGateway";
        c.serviceName = serviceNameForId(id);
        int ssuf = 2;
        while(usedSvc.find(gw::toLower(c.serviceName)) != usedSvc.end()) {
            c.serviceName = serviceNameForId(id) + "_" + std::to_string(ssuf++);
        }
        c.pipeName = pipeNameForId(id);
        int pp = 2;
        while(usedPipe.find(gw::toLower(c.pipeName)) != usedPipe.end()) {
            c.pipeName = pipeNameForId(id) + "_" + std::to_string(pp++);
        }
    }
    std::string nm = gw::trim(j.value("name", ""));
    if(!nm.empty()) c.name = nm;
    else if(!edit) c.name = c.da.displayName.empty() ? c.id : c.da.displayName;
    else if(c.name.empty()) c.name = c.id;
    c.endpoint = gw::trim(j.value("endpoint", c.endpoint));
    if(c.endpoint.empty()) c.endpoint = "opc.tcp://127.0.0.1:4840";
    c.username = j.value("username", c.username);
    if(j.contains("password")) c.password = j.value("password", c.password);
    c.reconnectMs = j.value("reconnectMs", c.reconnectMs);
    if(c.reconnectMs < 500) c.reconnectMs = 500;
    if(j.contains("da") && j["da"].is_object()) {
        std::string dn = gw::trim(j["da"].value("displayName", ""));
        if(!dn.empty()) c.da.displayName = dn;
        std::string ven = gw::trim(j["da"].value("vendor", ""));
        if(!ven.empty()) c.da.vendor = ven;
        // clsid/progId are intentionally not editable once created (COM identity)
    }
    if(c.da.displayName.empty()) c.da.displayName = c.name;
    int port = edit ? c.webPort : 0;
    if(j.contains("webPort") && j["webPort"].is_number()) port = j.value("webPort", port);
    if(!edit && port == 0) port = nextFreePort(bundles);
    if(port < 1 || port > 65535) { res["ok"] = false; res["error"] = "Некорректный web-порт"; return res; }
    if(port == g_httpPort) { res["ok"] = false; res["error"] = "Порт " + std::to_string(port) + " занят веб-интерфейсом менеджера"; return res; }
    for(size_t i = 0; i < bundles.size(); i++) {
        if(edit && bundles[i].id == id) continue;
        if(bundles[i].cfg.webPort == port) {
            res["ok"] = false;
            res["error"] = "Порт " + std::to_string(port) + " уже используется связкой '" + bundles[i].id + "'";
            return res;
        }
    }
    c.webPort = port;
    if(c.tagsFile.empty()) c.tagsFile = "tags.json";
    if(c.serviceName.empty()) c.serviceName = serviceNameForId(c.id);
    if(c.pipeName.empty()) c.pipeName = pipeNameForId(c.id);

    std::string dir = gw::joinPath(g_confDir, c.id);
    gw::ensureDir(g_confDir);
    gw::ensureDir(dir);
    std::string jp = gw::joinPath(dir, "bundle.json");
    if(!saveBundleConfig(c, jp)) {
        res["ok"] = false;
        res["error"] = "Не удалось записать " + jp;
        return res;
    }
    gw::logInfo(std::string(edit ? "Manager updated bundle '" : "Manager created bundle '") + c.id + "' port=" + std::to_string(c.webPort));
    res["ok"] = true;
    res["created"] = !edit;
    res["id"] = c.id;
    res["bundle"] = managerBundleEntry(BundleDir{c.id, jp, c});
    return res;
}

static json managerDeleteBundle(const json& req) {
    json res;
    std::string id = gw::trim(req.value("id", ""));
    BundleDir b;
    if(!findBundleDir(id, b)) { res["ok"] = false; res["error"] = "Связка не найдена"; return res; }
    bool svcExists = false; DWORD svcState = 0; std::string svcErr;
    svcQueryState(b.cfg.serviceName, svcExists, svcState, svcErr);
    if(svcExists) { res["ok"] = false; res["error"] = "Сначала удалите службу Windows для этой связки"; return res; }
    json st;
    if(probeBundleStatus(b.cfg.webPort, 300, st) && st.contains("bundle") && st["bundle"].is_object() &&
       st["bundle"].value("id", std::string("")) == b.id) {
        res["ok"] = false; res["error"] = "Связка запущена — остановите её перед удалением"; return res;
    }
    if(comIsRegistered(b.cfg.da.clsid, b.jsonPath)) {
        json ur = comToolAction(b.jsonPath, false, "unregister");
        if(!ur.value("ok", false)) {
            res["ok"] = false;
            res["error"] = "Не удалось снять регистрацию COM (нужны права администратора): " + ur.value("error", std::string(""));
            return res;
        }
    }
    std::string dir = gw::joinPath(g_confDir, b.id);
    if(!gw::removeDirRecursive(dir)) {
        res["ok"] = false; res["error"] = "Не удалось удалить папку " + dir; return res;
    }
    gw::logInfo("Manager deleted bundle '" + b.id + "'");
    res["ok"] = true;
    return res;
}

static json managerAction(const json& req) {
    json res;
    std::string id = gw::trim(req.value("id", ""));
    std::string action = req.value("action", "");
    BundleDir b;
    if(!findBundleDir(id, b)) { res["ok"] = false; res["error"] = "Связка не найдена"; return res; }
    std::string err;
    if(action == "register-com") return comToolAction(b.jsonPath, true, action);
    if(action == "unregister-com") return comToolAction(b.jsonPath, false, action);

    if(action == "install-service") {
        std::string exe = gw::joinPath(g_exeDir, "UaGateway.exe");
        std::string binPath = quoteArg(exe) + " --service --config " + quoteArg(b.jsonPath) +
                              " --service-name " + quoteArg(b.cfg.serviceName);
        bool autoStart = true;
        std::string st = req.value("startType", "auto");
        if(st == "demand" || st == "manual") autoStart = false;
        std::string display = "OPC DA Gateway - " + b.cfg.name + " (" + b.cfg.da.displayName + ")";
        std::string desc = "OPC UA -> OPC DA gateway service, bundle '" + b.cfg.id + "', DA server " + b.cfg.da.progId;
        if(!svcInstall(b.cfg.serviceName, display, desc, binPath, autoStart, err)) {
            res["ok"] = false; res["error"] = err; return res;
        }
        res["ok"] = true;
        res["message"] = "Служба установлена: " + b.cfg.serviceName;
        return res;
    }
    if(action == "uninstall-service") {
        if(!svcDelete(b.cfg.serviceName, err)) { res["ok"] = false; res["error"] = err; return res; }
        res["ok"] = true; res["message"] = "Служба удалена: " + b.cfg.serviceName; return res;
    }
    if(action == "start-service") {
        if(!svcStart(b.cfg.serviceName, err)) { res["ok"] = false; res["error"] = err; return res; }
        res["ok"] = true; res["message"] = "Служба запускается"; return res;
    }
    if(action == "stop-service") {
        if(!svcStop(b.cfg.serviceName, err)) { res["ok"] = false; res["error"] = err; return res; }
        res["ok"] = true; res["message"] = "Служба остановлена"; return res;
    }
    if(action == "start") {
        bool svcExists = false; DWORD svcState = 0; std::string svcErr;
        svcQueryState(b.cfg.serviceName, svcExists, svcState, svcErr);
        if(svcExists) {
            if(!svcStart(b.cfg.serviceName, err)) { res["ok"] = false; res["error"] = err; return res; }
            res["ok"] = true; res["message"] = "Служба запускается"; return res;
        }
        json st;
        if(probeBundleStatus(b.cfg.webPort, 300, st) && st.contains("bundle") && st["bundle"].is_object() &&
           st["bundle"].value("id", std::string("")) == b.id) {
            res["ok"] = true; res["message"] = "Связка уже запущена"; return res;
        }
        if(!spawnBundleProcess(b, err)) { res["ok"] = false; res["error"] = err; return res; }
        res["ok"] = true; res["message"] = "Процесс связки запущен (без службы)"; return res;
    }
    if(action == "stop") {
        bool svcExists = false; DWORD svcState = 0; std::string svcErr;
        svcQueryState(b.cfg.serviceName, svcExists, svcState, svcErr);
        if(svcExists) {
            if(svcState == SERVICE_RUNNING || svcState == SERVICE_START_PENDING) {
                if(!svcStop(b.cfg.serviceName, err)) { res["ok"] = false; res["error"] = err; return res; }
            }
            res["ok"] = true; res["message"] = "Служба остановлена"; return res;
        }
        if(!stopBundleProcess(b, err)) { res["ok"] = false; res["error"] = err; return res; }
        res["ok"] = true; res["message"] = "Связка остановлена"; return res;
    }
    res["ok"] = false;
    res["error"] = "Неизвестное действие: " + action;
    return res;
}

static json managerLogJson(const std::map<std::string, std::string>& q) {
    json res;
    std::string id = q.count("id") ? q.at("id") : "";
    std::string which = q.count("which") ? q.at("which") : "gateway";
    int tail = 200;
    if(q.count("tail")) { int t = atoi(q.at("tail").c_str()); if(t > 0 && t <= 5000) tail = t; }
    std::string path;
    if(which == "manager" || id.empty()) {
        path = gw::joinPath(g_logsDir, "manager.log");
    } else {
        BundleDir bd;
        if(!findBundleDir(id, bd)) { res["ok"] = false; res["error"] = "Связка не найдена"; return res; }
        if(which == "localda") path = gw::joinPath(gw::joinPath(g_logsDir, id), "localdaserver.log");
        else path = gw::joinPath(gw::joinPath(g_logsDir, id), "gateway.log");
    }
    std::string txt = gw::readTextFile(path, 512 * 1024);
    if(txt.empty()) {
        res["ok"] = true;
        res["path"] = path;
        res["text"] = "(лог пуст или ещё не создан)";
        return res;
    }
    if((int)txt.size() > 200 * 1024) txt = txt.substr(txt.size() - 200 * 1024);
    std::vector<std::string> lines;
    size_t pos = 0;
    while(pos <= txt.size()) {
        size_t nl = txt.find('\n', pos);
        std::string l = (nl == std::string::npos) ? txt.substr(pos) : txt.substr(pos, nl - pos);
        if(!l.empty() && l[l.size() - 1] == '\r') l.erase(l.size() - 1);
        lines.push_back(l);
        if(nl == std::string::npos) break;
        pos = nl + 1;
    }
    if((int)lines.size() > tail) lines.erase(lines.begin(), lines.begin() + ((int)lines.size() - tail));
    std::string out;
    for(size_t i = 0; i < lines.size(); i++) { out += lines[i]; out += "\r\n"; }
    res["ok"] = true;
    res["path"] = path;
    res["text"] = out;
    return res;
}

static void httpClientThread(SOCKET s);

// ---------------- bundle process API ----------------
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
    j["pid"] = (uint32_t)GetCurrentProcessId();
    j["manager"] = g_managerMode;
    j["managerUrl"] = managerUiUrl();
    json b;
    b["id"] = c.id;
    b["name"] = c.name;
    b["webPort"] = c.webPort;
    b["serviceName"] = c.serviceName;
    b["pipeName"] = c.pipeName;
    b["configPath"] = g_configPath;
    b["logsDir"] = gw::joinPath(g_logsDir, c.id);
    b["legacy"] = c.legacy;
    json bda;
    bda["displayName"] = c.da.displayName;
    bda["progId"] = c.da.progId;
    bda["clsid"] = c.da.clsid;
    bda["vendor"] = c.da.vendor;
    b["da"] = bda;
    j["bundle"] = b;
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

static void handleBundleApi(SOCKET s, const std::string& method, const std::string& path,
                            const std::string& body) {
    if(method == "GET" && path == "/api/status") {
        httpJson(s, 200, statusJson());
        return;
    }
    if(method == "GET" && path == "/api/config") {
        Config c;
        { std::lock_guard<std::mutex> lk(g_cfgMtx); c = g_cfg; }
        httpJson(s, 200, configToUiJson(c));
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
            c = g_cfg;
            if(j.contains("endpoint")) c.endpoint = j.value("endpoint", c.endpoint);
            if(j.contains("username")) c.username = j.value("username", c.username);
            if(j.contains("password")) c.password = j.value("password", c.password);
            if(j.contains("reconnectMs")) {
                c.reconnectMs = j.value("reconnectMs", c.reconnectMs);
                if(c.reconnectMs < 500) c.reconnectMs = 500;
            }
            if(j.contains("tags")) c.tags = parseTagsJson(j["tags"]);
        }
        bool saved = saveConfig(c);
        {
            std::lock_guard<std::mutex> lk(g_cfgMtx);
            g_cfg = c;
        }
        ensureStatesForConfig(c);
        g_reload = true;
        ipcSendJson(makeSetConfigJson());
        json r; r["ok"] = saved; r["saved"] = saved;
        if(!saved) r["error"] = "failed to write config file";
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
    if(method == "POST" && path == "/api/shutdown") {
        json r; r["ok"] = true;
        httpJson(s, 200, r);
        g_running = false;
        return;
    }
    json e; e["ok"] = false; e["error"] = "unknown API endpoint";
    httpJson(s, 404, e);
}

static void handleManagerApi(SOCKET s, const std::string& method, const std::string& path,
                             const std::map<std::string, std::string>& query, const std::string& body) {
    if(method == "GET" && path == "/api/manager/status") {
        httpJson(s, 200, managerStatusJson());
        return;
    }
    if(method == "POST" && path == "/api/manager/bundles") {
        json j = json::parse(body, nullptr, false);
        if(j.is_discarded() || !j.is_object()) {
            json e; e["ok"] = false; e["error"] = "invalid JSON";
            httpJson(s, 400, e); return;
        }
        json r = managerUpsertBundle(j);
        httpJson(s, 200, r);
        return;
    }
    if(method == "POST" && path == "/api/manager/delete") {
        json j = json::parse(body, nullptr, false);
        if(j.is_discarded() || !j.is_object()) {
            json e; e["ok"] = false; e["error"] = "invalid JSON";
            httpJson(s, 400, e); return;
        }
        httpJson(s, 200, managerDeleteBundle(j));
        return;
    }
    if(method == "POST" && path == "/api/manager/action") {
        json j = json::parse(body, nullptr, false);
        if(j.is_discarded() || !j.is_object()) {
            json e; e["ok"] = false; e["error"] = "invalid JSON";
            httpJson(s, 400, e); return;
        }
        json r = managerAction(j);
        gw::logInfo("Manager action '" + j.value("action", std::string("")) + "' on '" + j.value("id", std::string("")) +
                    "': " + (r.value("ok", false) ? "ok" : ("error: " + r.value("error", std::string("")))));
        httpJson(s, 200, r);
        return;
    }
    if(method == "GET" && path == "/api/manager/log") {
        httpJson(s, 200, managerLogJson(query));
        return;
    }
    json e; e["ok"] = false; e["error"] = "unknown manager API endpoint";
    httpJson(s, 404, e);
}

static void handleApi(SOCKET s, const std::string& method, const std::string& path,
                      const std::map<std::string, std::string>& query, const std::string& body) {
    if(g_managerMode) handleManagerApi(s, method, path, query, body);
    else handleBundleApi(s, method, path, body);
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
    std::string queryStr;
    size_t q = path.find('?');
    if(q != std::string::npos) { queryStr = path.substr(q + 1); path = path.substr(0, q); }
    path = urlDecode(path);
    std::map<std::string, std::string> query = parseQuery(queryStr);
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
        if(path.compare(0, 5, "/api/") == 0) handleApi(s, method, path, query, body);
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
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if(ls == INVALID_SOCKET) { gw::logError("HTTP: socket() failed"); return; }
    int yes = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((u_short)g_httpPort);
    if(bind(ls, (sockaddr*)&addr, sizeof(addr)) != 0) {
        gw::logError("HTTP: bind 127.0.0.1:" + std::to_string(g_httpPort) +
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
    gw::logInfo(std::string("Web UI listening on http://127.0.0.1:") + std::to_string(g_httpPort) + "/ (" +
                (g_managerMode ? "manager" : "bundle") + ")");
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

static BOOL WINAPI consoleCtrlHandler(DWORD ctrl) {
    (void)ctrl;
    g_running = false;
    return TRUE;
}

// ---------------- runtime / service ----------------
static SERVICE_STATUS_HANDLE g_svcStatusHandle = NULL;
static SERVICE_STATUS g_svcStatus;

static void svcReport(DWORD state, DWORD win32Exit = 0, DWORD waitHint = 0) {
    if(!g_svcStatusHandle) return;
    static DWORD checkpoint = 1;
    g_svcStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_svcStatus.dwCurrentState = state;
    g_svcStatus.dwWin32ExitCode = win32Exit;
    g_svcStatus.dwServiceSpecificExitCode = 0;
    g_svcStatus.dwCheckPoint = (state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING) ? checkpoint++ : 0;
    g_svcStatus.dwWaitHint = waitHint;
    g_svcStatus.dwControlsAccepted = (state == SERVICE_RUNNING) ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN) : 0;
    SetServiceStatus(g_svcStatusHandle, &g_svcStatus);
}

static void WINAPI svcCtrlHandler(DWORD ctrl) {
    if(ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        svcReport(SERVICE_STOP_PENDING, 0, 8000);
        g_running = false;
    } else if(ctrl == SERVICE_CONTROL_INTERROGATE) {
        svcReport(g_svcStatus.dwCurrentState ? g_svcStatus.dwCurrentState : SERVICE_RUNNING);
    }
}

static int runGatewayLoop() {
    gw::WsaInit wsa;
    if(!wsa.ok) {
        gw::logError("WSAStartup failed");
        return 1;
    }
    std::thread httpThread(httpThreadMain);
    std::thread ipcThread;
    std::thread uaThread;
    if(!g_managerMode) {
        ipcThread = std::thread(ipcThreadMain);
        uaThread = std::thread(uaThreadMain);
    }
    gw::logInfo(g_managerMode ? "Manager started" : "UaGateway started");
    while(g_running) Sleep(200);
    gw::logInfo("Shutting down...");
    if(g_managerMode) {
        stopAllTrackedChildren();
    }
    if(g_listenSock != INVALID_SOCKET) {
        closesocket(g_listenSock);
        g_listenSock = INVALID_SOCKET;
    }
    if(httpThread.joinable()) httpThread.join();
    if(ipcThread.joinable()) ipcThread.join();
    if(uaThread.joinable()) uaThread.join();
    closeAllIpc();
    if(!g_managerMode) stopLocalDaProcess();
    gw::logInfo(g_managerMode ? "Manager stopped" : "UaGateway stopped");
    return 0;
}

static void WINAPI serviceMain(DWORD argc, char** argv) {
    (void)argc; (void)argv;
    g_svcStatusHandle = RegisterServiceCtrlHandlerA(g_serviceName.c_str(), svcCtrlHandler);
    if(!g_svcStatusHandle) return;
    memset(&g_svcStatus, 0, sizeof(g_svcStatus));
    svcReport(SERVICE_START_PENDING, 0, 5000);
    svcReport(SERVICE_RUNNING);
    int rc = runGatewayLoop();
    svcReport(SERVICE_STOPPED, (DWORD)rc);
}

static int runServiceCommand(const std::string& action, const std::string& configArg, const std::string& startType) {
    std::string cfgPath = gw::fullPath(configArg);
    Config c;
    std::string err;
    if(!loadBundleFromFile(cfgPath, c, &err)) {
        printf("ERROR: %s\n", err.c_str());
        return 1;
    }
    std::string id = c.legacy ? "default" : c.id;
    gw::ensureDir(gw::joinPath(g_logsDir, id));
    gw::logInit(gw::joinPath(gw::joinPath(g_logsDir, id), "gateway.log"));
    std::string svcName = c.serviceName.empty() ? serviceNameForId(id) : c.serviceName;
    bool ok = false;
    std::string msg;
    if(action == "install") {
        std::string exe = gw::joinPath(g_exeDir, "UaGateway.exe");
        std::string binPath = quoteArg(exe) + " --service --config " + quoteArg(cfgPath) +
                              " --service-name " + quoteArg(svcName);
        std::string display = "OPC DA Gateway - " + c.name + " (" + c.da.displayName + ")";
        std::string desc = "OPC UA -> OPC DA gateway service, bundle '" + id + "', DA server " + c.da.progId;
        ok = svcInstall(svcName, display, desc, binPath, startType != "demand", msg);
        if(ok) msg = "Служба установлена: " + svcName + " (binPath: " + binPath + ")";
    } else if(action == "uninstall") {
        ok = svcDelete(svcName, msg);
        if(ok) msg = "Служба удалена: " + svcName;
    } else if(action == "start") {
        ok = svcStart(svcName, msg);
        if(ok) msg = "Служба запускается: " + svcName;
    } else if(action == "stop") {
        ok = svcStop(svcName, msg);
        if(ok) msg = "Служба остановлена: " + svcName;
    }
    if(ok) { printf("%s\n", msg.c_str()); gw::logInfo(msg); return 0; }
    printf("ERROR: %s\n", msg.c_str());
    gw::logError(msg);
    return 1;
}

static void loadManagerConfig() {
    g_managerMode = true;
    std::string mp = gw::joinPath(g_confDir, "manager.json");
    g_httpPort = 8081;
    std::string txt = gw::readTextFile(mp);
    if(!txt.empty()) {
        try {
            json j = json::parse(txt);
            g_httpPort = j.value("managerPort", 8081);
        } catch(...) { gw::logWarn("manager.json parse error, using port 8081"); }
    } else {
        json j; j["managerPort"] = g_httpPort;
        gw::writeTextFile(mp, j.dump(2));
    }
    if(g_httpPort < 1 || g_httpPort > 65535) g_httpPort = 8081;
    gw::logInfo("Manager config port=" + std::to_string(g_httpPort));
}

int main(int argc, char** argv) {
    g_exeDir = gw::exeDir();
    g_confDir = gw::joinPath(g_exeDir, "conf");
    g_logsDir = gw::joinPath(g_exeDir, "logs");
    gw::ensureDir(g_logsDir);
    gw::ensureDir(g_confDir);
    std::string configArg;
    bool wantService = false;
    std::string serviceNameArg;
    std::string svcCmd;
    std::string startType = "auto";

    for(int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if((a == "--config" || a == "-c" || a == "--bundle") && i + 1 < argc) configArg = argv[++i];
        else if(a == "--manager") { /* default mode */ }
        else if(a == "--service") wantService = true;
        else if(a == "--service-name" && i + 1 < argc) serviceNameArg = argv[++i];
        else if(a == "--install-service") svcCmd = "install";
        else if(a == "--uninstall-service") svcCmd = "uninstall";
        else if(a == "--start-service") svcCmd = "start";
        else if(a == "--stop-service") svcCmd = "stop";
        else if(a == "--startup" && i + 1 < argc) startType = argv[++i];
        else if(a == "--help" || a == "-h" || a == "/?") {
            printf("Usage:\n"
                   "  UaGateway.exe [--manager]                     start manager web UI (default)\n"
                   "  UaGateway.exe --config <bundle.json>          run one bundle in console\n"
                   "  UaGateway.exe --service --config <bundle.json> --service-name <name>\n"
                   "  UaGateway.exe --install-service --config <bundle.json> [--startup auto|demand]\n"
                   "  UaGateway.exe --uninstall-service --config <bundle.json>\n"
                   "  UaGateway.exe --start-service --config <bundle.json>\n"
                   "  UaGateway.exe --stop-service --config <bundle.json>\n");
            return 0;
        }
    }

    if(!svcCmd.empty()) {
        if(configArg.empty()) { printf("ERROR: --config <bundle.json> is required\n"); return 1; }
        return runServiceCommand(svcCmd, configArg, startType);
    }

    if(wantService) {
        if(configArg.empty()) { printf("ERROR: --config <bundle.json> is required for --service\n"); return 1; }
        g_serviceMode = true;
        g_configPath = gw::fullPath(configArg);
        std::string id = peekBundleId(g_configPath);
        std::string logDir = gw::joinPath(g_logsDir, id);
        gw::ensureDir(logDir);
        gw::logInit(gw::joinPath(logDir, "gateway.log"));
        g_serviceName = serviceNameArg.empty() ? serviceNameForId(id) : serviceNameArg;
        loadConfig();
        if(serviceNameArg.empty()) g_serviceName = g_cfg.serviceName.empty() ? serviceNameForId(id) : g_cfg.serviceName;
        g_httpPort = g_cfg.webPort;
        SERVICE_TABLE_ENTRYA table[] = {
            {(LPSTR)g_serviceName.c_str(), (LPSERVICE_MAIN_FUNCTIONA)serviceMain},
            {NULL, NULL}
        };
        if(!StartServiceCtrlDispatcherA(table)) {
            gw::logError("StartServiceCtrlDispatcher failed, error=" + std::to_string((unsigned long)GetLastError()));
            return 1;
        }
        return 0;
    }

    if(!configArg.empty()) {
        g_managerMode = false;
        g_configPath = gw::fullPath(configArg);
        std::string id = peekBundleId(g_configPath);
        std::string logDir = gw::joinPath(g_logsDir, id);
        gw::ensureDir(logDir);
        gw::logInit(gw::joinPath(logDir, "gateway.log"));
        loadConfig();
        g_httpPort = g_cfg.webPort;
        SetConsoleCtrlHandler(consoleCtrlHandler, TRUE);
        return runGatewayLoop();
    }

    // Manager mode (default)
    gw::logInit(gw::joinPath(g_logsDir, "manager.log"));
    loadManagerConfig();
    migrateLegacyIfNeeded();
    SetConsoleCtrlHandler(consoleCtrlHandler, TRUE);
    return runGatewayLoop();
}
