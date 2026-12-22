#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <string>
#include <vector>
#include <mutex>
#include <cstdint>

namespace gw {

std::string exeDir();
std::string joinPath(const std::string& a, const std::string& b);
std::string dirName(const std::string& path);
std::string fullPath(const std::string& path);
std::string baseName(const std::string& path);
void ensureDir(const std::string& path);
bool removeDirRecursive(const std::string& path);
std::vector<std::string> listSubDirs(const std::string& path);

uint64_t nowUnixMs();
std::string nowText();
std::string timestampText();

void logInit(const std::string& file);
void logMsg(const char* level, const std::string& msg);
void logInfo(const std::string& m);
void logWarn(const std::string& m);
void logError(const std::string& m);

std::wstring utf8ToWide(const std::string& s);
std::string wideToUtf8(const std::wstring& w);
std::string trim(const std::string& s);
std::string toLower(std::string s);
std::string readTextFile(const std::string& path, size_t maxBytes = 4 * 1024 * 1024);
bool writeTextFile(const std::string& path, const std::string& data);

struct WsaInit {
    WsaInit();
    ~WsaInit();
    bool ok;
};

const char* kPipeName();
std::string pipeFullPath(const std::string& pipeName);
bool runProcessCapture(const std::string& cmdLine, const std::string& cwd,
                       std::string& output, DWORD& exitCode, int timeoutMs = 15000);

class PipeConn {
public:
    PipeConn();
    ~PipeConn();
    void close();
    bool connect(const std::string& name, int timeoutMs);
    bool sendLine(const std::string& line);
    // timeoutMs < 0 : wait forever (poll slices internally)
    bool recvLine(std::string& out, int timeoutMs);
    bool isOpen() const { return h_ != INVALID_HANDLE_VALUE; }
    HANDLE handle() const { return h_; }
private:
    HANDLE h_;
    mutable std::mutex wmtx_;
    std::string rbuf_;
};

} // namespace gw
