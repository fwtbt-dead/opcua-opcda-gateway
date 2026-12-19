#include "common.h"
#include <cstdio>
#include <cstring>
#include <vector>
#include <algorithm>

namespace gw {

static std::mutex g_logMtx;
static std::string g_logFile;
static FILE* g_logFp = nullptr;

std::string exeDir() {
    char buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameA(NULL, buf, sizeof(buf));
    std::string p(buf, n);
    size_t pos = p.find_last_of("\\/");
    if(pos == std::string::npos) return ".";
    return p.substr(0, pos);
}

std::string joinPath(const std::string& a, const std::string& b) {
    if(a.empty()) return b;
    char c = a[a.size() - 1];
    if(c == '\\' || c == '/') return a + b;
    return a + "\\" + b;
}

void ensureDir(const std::string& path) {
    if(path.empty()) return;
    CreateDirectoryA(path.c_str(), NULL);
}

uint64_t nowUnixMs() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER li;
    li.LowPart = ft.dwLowDateTime;
    li.HighPart = ft.dwHighDateTime;
    return (li.QuadPart - 116444736000000000ULL) / 10000ULL;
}

static std::string formatTime(const SYSTEMTIME& st) {
    char b[64];
    snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d.%03d",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return b;
}

std::string timestampText() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    return formatTime(st);
}

std::string nowText() { return timestampText(); }

void logInit(const std::string& file) {
    std::lock_guard<std::mutex> lk(g_logMtx);
    if(g_logFp) { fclose(g_logFp); g_logFp = nullptr; }
    g_logFile = file;
    if(file.empty()) return;
    // simple rotation at 2 MB
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if(GetFileAttributesExA(file.c_str(), GetFileExInfoStandard, &fad)) {
        ULARGE_INTEGER sz;
        sz.LowPart = fad.nFileSizeLow;
        sz.HighPart = fad.nFileSizeHigh;
        if(sz.QuadPart > 2 * 1024 * 1024) {
            std::string old = file + ".old";
            DeleteFileA(old.c_str());
            MoveFileA(file.c_str(), old.c_str());
        }
    }
    g_logFp = fopen(file.c_str(), "ab");
}

void logMsg(const char* level, const std::string& msg) {
    std::lock_guard<std::mutex> lk(g_logMtx);
    std::string line = timestampText() + " [" + level + "] " + msg + "\r\n";
    if(g_logFp) {
        fwrite(line.data(), 1, line.size(), g_logFp);
        fflush(g_logFp);
    }
    fwrite(line.data(), 1, line.size(), stderr);
}

void logInfo(const std::string& m) { logMsg("INFO", m); }
void logWarn(const std::string& m) { logMsg("WARN", m); }
void logError(const std::string& m) { logMsg("ERROR", m); }

std::wstring utf8ToWide(const std::string& s) {
    if(s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    if(n <= 0) {
        n = MultiByteToWideChar(CP_ACP, 0, s.c_str(), (int)s.size(), NULL, 0);
        std::wstring w(n, L'\0');
        if(n > 0) MultiByteToWideChar(CP_ACP, 0, s.c_str(), (int)s.size(), &w[0], n);
        return w;
    }
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

std::string wideToUtf8(const std::wstring& w) {
    if(w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    if(n <= 0) return std::string();
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
    return s;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while(a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    while(b > a && (s[b-1] == ' ' || s[b-1] == '\t' || s[b-1] == '\r' || s[b-1] == '\n')) b--;
    return s.substr(a, b - a);
}

std::string toLower(std::string s) {
    for(size_t i = 0; i < s.size(); i++) {
        if(s[i] >= 'A' && s[i] <= 'Z') s[i] = (char)(s[i] - 'A' + 'a');
    }
    return s;
}

std::string readTextFile(const std::string& path, size_t maxBytes) {
    FILE* f = fopen(path.c_str(), "rb");
    if(!f) return std::string();
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if(sz < 0) { fclose(f); return std::string(); }
    if((size_t)sz > maxBytes) sz = (long)maxBytes;
    std::string out((size_t)sz, '\0');
    if(sz > 0) {
        size_t rd = fread(&out[0], 1, (size_t)sz, f);
        out.resize(rd);
    }
    fclose(f);
    return out;
}

bool writeTextFile(const std::string& path, const std::string& data) {
    std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if(!f) return false;
    size_t wr = data.empty() ? 0 : fwrite(data.data(), 1, data.size(), f);
    fclose(f);
    if(wr != data.size()) { DeleteFileA(tmp.c_str()); return false; }
    if(!MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(tmp.c_str());
        return false;
    }
    return true;
}

WsaInit::WsaInit() {
    WSADATA wd;
    ok = (WSAStartup(MAKEWORD(2, 2), &wd) == 0);
}
WsaInit::~WsaInit() {
    if(ok) WSACleanup();
}

const char* kPipeName() {
    return "\\\\.\\pipe\\OpcDaGatewayIpc";
}

PipeConn::PipeConn() : h_(INVALID_HANDLE_VALUE) {}
PipeConn::~PipeConn() { close(); }

void PipeConn::close() {
    if(h_ != INVALID_HANDLE_VALUE) {
        CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
    }
    rbuf_.clear();
}

bool PipeConn::connect(const std::string& name, int timeoutMs) {
    close();
    ULONGLONG start = GetTickCount();
    for(;;) {
        HANDLE h = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if(h != INVALID_HANDLE_VALUE) {
            h_ = h;
            rbuf_.clear();
            return true;
        }
        if(timeoutMs >= 0 && (int)(GetTickCount() - start) >= timeoutMs) return false;
        Sleep(100);
    }
}

bool PipeConn::sendLine(const std::string& line) {
    std::lock_guard<std::mutex> lk(wmtx_);
    if(h_ == INVALID_HANDLE_VALUE) return false;
    std::string data = line;
    data.push_back('\n');
    size_t off = 0;
    while(off < data.size()) {
        DWORD wr = 0;
        if(!WriteFile(h_, data.data() + off, (DWORD)(data.size() - off), &wr, NULL) || wr == 0)
            return false;
        off += wr;
    }
    return true;
}

bool PipeConn::recvLine(std::string& out, int timeoutMs) {
    ULONGLONG start = GetTickCount();
    for(;;) {
        size_t nl = rbuf_.find('\n');
        if(nl != std::string::npos) {
            out = rbuf_.substr(0, nl);
            if(!out.empty() && out[out.size() - 1] == '\r') out.erase(out.size() - 1);
            rbuf_.erase(0, nl + 1);
            return true;
        }
        if(h_ == INVALID_HANDLE_VALUE) return false;
        DWORD avail = 0;
        if(!PeekNamedPipe(h_, NULL, 0, NULL, &avail, NULL)) {
            return false;
        }
        if(avail > 0) {
            char tmp[8192];
            DWORD want = avail > sizeof(tmp) ? (DWORD)sizeof(tmp) : avail;
            DWORD rd = 0;
            if(!ReadFile(h_, tmp, want, &rd, NULL) || rd == 0) return false;
            rbuf_.append(tmp, rd);
            continue;
        }
        if(timeoutMs >= 0 && (int)(GetTickCount() - start) >= timeoutMs) return false;
        Sleep(20);
    }
}

} // namespace gw
