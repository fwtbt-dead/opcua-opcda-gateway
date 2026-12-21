// LocalDaServer.exe - local-only OPC DA 2.05a (subset) server + IPC server.
// Windows XP SP3 .. Windows 10, 32-bit, MinGW-w64 (win32 threads).
#define _WIN32_WINNT 0x0501
#define WINVER 0x0501

#include "common.h"
#include <objbase.h>
#include <oleauto.h>
#include <ocidl.h>
#include <olectl.h>
#include <atomic>
#include <thread>
#include <map>
#include <set>
#include <vector>
#include <string>
#include <mutex>
#include <cstdio>
#include <cstring>
#include <algorithm>

#include "json.hpp"
using json = nlohmann::json;

#ifndef STDMETHODCALLTYPE
#define STDMETHODCALLTYPE __stdcall
#endif
#ifndef CONNECT_E_NOCONNECTION
#define CONNECT_E_NOCONNECTION ((HRESULT)0x80040200L)
#endif
#ifndef CONNECT_E_ADVISELIMIT
#define CONNECT_E_ADVISELIMIT ((HRESULT)0x80040201L)
#endif
#ifndef CONNECT_E_CANNOTCONNECT
#define CONNECT_E_CANNOTCONNECT ((HRESULT)0x80040202L)
#endif

// ---------------- OPC DA 2.05a types ----------------
typedef DWORD OPCHANDLE;
typedef DWORD OPCSERVERSTATE;
typedef DWORD OPCENUMSCOPE;
typedef DWORD OPCNAMESPACETYPE;
typedef DWORD OPCBROWSEDIRECTION;
typedef DWORD OPCBROWSETYPE;
typedef DWORD OPCDATASOURCE;

enum {
    OPC_STATUS_RUNNING = 1,
    OPC_ENUM_PRIVATE_CONNECTIONS = 1, OPC_ENUM_PUBLIC_CONNECTIONS = 2, OPC_ENUM_ALL_CONNECTIONS = 3,
    OPC_ENUM_PRIVATE = 4, OPC_ENUM_PUBLIC = 5, OPC_ENUM_ALL = 6,
    OPC_NS_HIERARCHIAL = 1, OPC_NS_FLAT = 2,
    OPC_BROWSE_UP = 1, OPC_BROWSE_DOWN = 2, OPC_BROWSE_TO = 3,
    OPC_BRANCH = 1, OPC_LEAF = 2, OPC_FLAT = 3,
    OPC_DS_CACHE = 1, OPC_DS_DEVICE = 2,
    OPC_READABLE = 1, OPC_WRITEABLE = 2,
    OPC_QUALITY_BAD = 0x00, OPC_QUALITY_UNCERTAIN = 0x40, OPC_QUALITY_GOOD = 0xC0
};

#ifndef OPC_E_INVALIDHANDLE
#define OPC_E_INVALIDHANDLE ((HRESULT)0xC0040001L)
#define OPC_E_UNKNOWNITEMID ((HRESULT)0xC0040002L)
#define OPC_E_INVALIDITEMID ((HRESULT)0xC0040003L)
#define OPC_E_INVALIDFILTER ((HRESULT)0xC0040004L)
#define OPC_E_UNKNOWNPATH ((HRESULT)0xC0040005L)
#define OPC_E_BADTYPE ((HRESULT)0xC0040008L)
#endif

typedef struct {
    LPWSTR szAccessPath;
    LPWSTR szItemID;
    BOOL bActive;
    OPCHANDLE hClient;
    DWORD dwBlobSize;
    BYTE *pBlob;
    VARTYPE vtRequestedDataType;
    WORD wReserved;
} OPCITEMDEF;

typedef struct {
    OPCHANDLE hServer;
    VARTYPE vtCanonicalDataType;
    WORD wReserved;
    DWORD dwAccessRights;
    DWORD dwBlobSize;
    BYTE *pBlob;
} OPCITEMRESULT;

typedef struct {
    OPCHANDLE hClient;
    FILETIME ftTimeStamp;
    WORD wQuality;
    WORD wReserved;
    VARIANT vDataValue;
} OPCITEMSTATE;

typedef struct {
    FILETIME ftStartTime;
    FILETIME ftCurrentTime;
    FILETIME ftLastUpdateTime;
    OPCSERVERSTATE dwServerState;
    DWORD dwGroupCount;
    DWORD dwBandWidth;
    WORD wMajorVersion;
    WORD wMinorVersion;
    WORD wBuildNumber;
    WORD wReserved;
    LPWSTR szVendorInfo;
} OPCSERVERSTATUS;

// ---------------- GUIDs ----------------
static const CLSID CLSID_LocalDaServer =
    {0x7b3a2f10, 0x9c4e, 0x4d6b, {0xa1, 0xe2, 0x5f, 0x8c, 0x3d, 0x7e, 0x9b, 0x21}};
static const IID IID_IOPCServer =
    {0x39c13a4d, 0x011e, 0x11d0, {0x96, 0x75, 0x00, 0x20, 0xaf, 0xd8, 0xad, 0xb3}};
static const IID IID_IOPCCommon =
    {0xf31dfde2, 0x07b6, 0x11d2, {0xb2, 0xd8, 0x00, 0x60, 0x08, 0x3b, 0xa1, 0xfb}};
static const IID IID_IOPCBrowseServerAddressSpace =
    {0x39c13a4f, 0x011e, 0x11d0, {0x96, 0x75, 0x00, 0x20, 0xaf, 0xd8, 0xad, 0xb3}};
static const IID IID_IOPCItemMgt =
    {0x39c13a54, 0x011e, 0x11d0, {0x96, 0x75, 0x00, 0x20, 0xaf, 0xd8, 0xad, 0xb3}};
static const IID IID_IOPCGroupStateMgt =
    {0x39c13a50, 0x011e, 0x11d0, {0x96, 0x75, 0x00, 0x20, 0xaf, 0xd8, 0xad, 0xb3}};
static const IID IID_IOPCSyncIO =
    {0x39c13a52, 0x011e, 0x11d0, {0x96, 0x75, 0x00, 0x20, 0xaf, 0xd8, 0xad, 0xb3}};
static const IID IID_IOPCAsyncIO2 =
    {0x39c13a71, 0x011e, 0x11d0, {0x96, 0x75, 0x00, 0x20, 0xaf, 0xd8, 0xad, 0xb3}};
static const IID IID_IOPCDataCallback =
    {0x39c13a70, 0x011e, 0x11d0, {0x96, 0x75, 0x00, 0x20, 0xaf, 0xd8, 0xad, 0xb3}};
static bool guidEq(REFIID a, const GUID& b) {
    return memcmp(&a, &b, sizeof(GUID)) == 0;
}

// ---------------- OPC DA interfaces ----------------
struct IOPCServer : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE AddGroup(LPCWSTR szName, BOOL bActive,
        DWORD dwRequestedUpdateRate, OPCHANDLE hClientGroup, LONG *pTimeBias,
        FLOAT *pPercentDeadband, DWORD dwLCID, OPCHANDLE *phServerGroup,
        DWORD *pRevisedUpdateRate, REFIID riid, LPUNKNOWN *ppUnk) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetErrorString(HRESULT dwError, LCID dwLocale,
        LPWSTR *ppString) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetGroupByName(LPCWSTR szName, REFIID riid,
        LPUNKNOWN *ppUnk) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetStatus(OPCSERVERSTATUS **ppServerStatus) = 0;
    virtual HRESULT STDMETHODCALLTYPE RemoveGroup(OPCHANDLE hServerGroup, BOOL bForce) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateGroupEnumerator(OPCENUMSCOPE dwScope, REFIID riid, LPUNKNOWN *ppUnk) = 0;
};

struct IOPCCommon : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetLocaleID(LCID dwLcid) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetLocaleID(LCID *pdwLcid) = 0;
    virtual HRESULT STDMETHODCALLTYPE QueryAvailableLocaleIDs(DWORD *pdwCount, LCID **pdwLcid) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetErrorString(HRESULT dwError, LPWSTR *ppString) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetClientName(LPCWSTR szClientName) = 0;
};

struct IOPCBrowseServerAddressSpace : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE QueryOrganization(OPCNAMESPACETYPE *pNameSpaceType) = 0;
    virtual HRESULT STDMETHODCALLTYPE ChangeBrowsePosition(OPCBROWSEDIRECTION dwBrowseDirection, LPCWSTR szString) = 0;
    virtual HRESULT STDMETHODCALLTYPE BrowseOPCItemIDs(OPCBROWSETYPE dwBrowseFilterType,
        LPCWSTR szFilterCriteria, VARTYPE vtDataTypeFilter, DWORD dwAccessRightsFilter,
        IEnumString **ppIEnumString) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetItemID(LPCWSTR szItemDataID, LPWSTR *szItemID) = 0;
    virtual HRESULT STDMETHODCALLTYPE BrowseAccessPaths(LPCWSTR szItemID, IEnumString **ppIEnumString) = 0;
};

struct IOPCItemMgt : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE AddItems(DWORD dwCount, OPCITEMDEF *pItemArray,
        OPCITEMRESULT **ppAddResults, HRESULT **ppErrors) = 0;
    virtual HRESULT STDMETHODCALLTYPE ValidateItems(DWORD dwCount, OPCITEMDEF *pItemArray,
        BOOL bBlobUpdate, OPCITEMRESULT **ppValidationResults, HRESULT **ppErrors) = 0;
    virtual HRESULT STDMETHODCALLTYPE RemoveItems(DWORD dwCount, OPCHANDLE *phServer, HRESULT **ppErrors) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetActiveState(DWORD dwCount, OPCHANDLE *phServer, BOOL bActive, HRESULT **ppErrors) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetClientHandles(DWORD dwCount, OPCHANDLE *phServer, OPCHANDLE *phClient, HRESULT **ppErrors) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDatatypes(DWORD dwCount, OPCHANDLE *phServer, VARTYPE *pRequestedDatatypes, HRESULT **ppErrors) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateEnumerator(REFIID riid, LPUNKNOWN *ppUnk) = 0;
};

struct IOPCGroupStateMgt : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetState(DWORD *pUpdateRate, BOOL *pActive, LPWSTR *ppName,
        LONG *pTimeBias, FLOAT *pPercentDeadband, DWORD *pLCID, OPCHANDLE *phClientGroup,
        OPCHANDLE *phServerGroup) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetState(DWORD *pRequestedUpdateRate, DWORD *pRevisedUpdateRate,
        BOOL *pActive, LONG *pTimeBias, FLOAT *pPercentDeadband, DWORD *pLCID,
        OPCHANDLE *phClientGroup) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetName(LPCWSTR szName) = 0;
    virtual HRESULT STDMETHODCALLTYPE CloneGroup(LPCWSTR szName, REFIID riid, LPUNKNOWN *ppUnk) = 0;
};

struct IOPCSyncIO : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Read(OPCDATASOURCE dwSource, DWORD dwCount,
        OPCHANDLE *phServer, OPCITEMSTATE **ppItemValues, HRESULT **ppErrors) = 0;
    virtual HRESULT STDMETHODCALLTYPE Write(DWORD dwCount, OPCHANDLE *phServer,
        VARIANT *pItemValues, HRESULT **ppErrors) = 0;
};

struct IOPCAsyncIO2 : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Read(DWORD dwCount, OPCHANDLE *phServer,
        DWORD dwTransactionID, DWORD *pdwCancelID, HRESULT **ppErrors) = 0;
    virtual HRESULT STDMETHODCALLTYPE Write(DWORD dwCount, OPCHANDLE *phServer,
        VARIANT *pItemValues, DWORD dwTransactionID, DWORD *pdwCancelID, HRESULT **ppErrors) = 0;
    virtual HRESULT STDMETHODCALLTYPE Refresh2(OPCDATASOURCE dwSource, DWORD dwTransactionID,
        DWORD *pdwCancelID) = 0;
    virtual HRESULT STDMETHODCALLTYPE Cancel2(DWORD dwCancelID) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEnable(BOOL bEnable) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetEnable(BOOL *pbEnable) = 0;
};

struct IOPCDataCallback : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE OnDataChange(DWORD dwTransID, OPCHANDLE hGroup,
        HRESULT hrMasterquality, HRESULT hrMastererror, DWORD dwCount,
        OPCHANDLE *phClientItems, VARIANT *pvValues, WORD *pwQualities,
        FILETIME *pftTimeStamps, HRESULT *pErrors) = 0;
    virtual HRESULT STDMETHODCALLTYPE OnReadComplete(DWORD dwTransID, OPCHANDLE hGroup,
        HRESULT hrMasterquality, HRESULT hrMastererror, DWORD dwCount,
        OPCHANDLE *phClientItems, VARIANT *pvValues, WORD *pwQualities,
        FILETIME *pftTimeStamps, HRESULT *pErrors) = 0;
    virtual HRESULT STDMETHODCALLTYPE OnWriteComplete(DWORD dwTransID, OPCHANDLE hGroup,
        HRESULT hrMastererr, DWORD dwCount, OPCHANDLE *pClienthandles, HRESULT *pErrors) = 0;
    virtual HRESULT STDMETHODCALLTYPE OnCancelComplete(DWORD dwTransID, OPCHANDLE hGroup) = 0;
};

// ---------------- helpers ----------------
static std::string guidToStr(REFIID g) {
    char b[64];
    const unsigned char *p = (const unsigned char*)&g;
    snprintf(b, sizeof(b), "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        (unsigned long)g.Data1, (unsigned)g.Data2, (unsigned)g.Data3,
        p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15]);
    return b;
}

static LPWSTR allocTaskWide(const std::wstring& s) {
    size_t bytes = (s.size() + 1) * sizeof(wchar_t);
    LPWSTR p = (LPWSTR)CoTaskMemAlloc(bytes);
    if(p) { memcpy(p, s.c_str(), bytes); }
    return p;
}
static LPWSTR allocTaskStr(const std::string& utf8) {
    return allocTaskWide(gw::utf8ToWide(utf8));
}
static BSTR allocBstr(const std::wstring& s) {
    return SysAllocStringLen(s.c_str(), (UINT)s.size());
}
static HRESULT allocErrors(DWORD count, HRESULT **out) {
    DWORD n = count ? count : 1;
    HRESULT *p = (HRESULT*)CoTaskMemAlloc(sizeof(HRESULT) * n);
    if(!p) return E_OUTOFMEMORY;
    for(DWORD i = 0; i < count; i++) p[i] = S_OK;
    *out = p;
    return S_OK;
}
static FILETIME unixMsToFileTime(uint64_t ms) {
    ULARGE_INTEGER li;
    li.QuadPart = ms * 10000ULL + 116444736000000000ULL;
    FILETIME ft;
    ft.dwLowDateTime = li.LowPart;
    ft.dwHighDateTime = li.HighPart;
    return ft;
}

static VARTYPE varTypeFromName(const std::string& raw) {
    std::string s = gw::toLower(gw::trim(raw));
    if(s.empty() || s == "auto" || s == "any") return VT_EMPTY;
    if(s == "bool" || s == "boolean" || s == "vt_bool") return VT_BOOL;
    if(s == "int8" || s == "vt_i1") return VT_I1;
    if(s == "uint8" || s == "vt_ui1") return VT_UI1;
    if(s == "int16" || s == "vt_i2") return VT_I2;
    if(s == "uint16" || s == "vt_ui2") return VT_UI2;
    if(s == "int32" || s == "int" || s == "vt_i4") return VT_I4;
    if(s == "uint32" || s == "uint" || s == "vt_ui4") return VT_UI4;
    if(s == "int64" || s == "vt_i8") return VT_I8;
    if(s == "uint64" || s == "vt_ui8") return VT_UI8;
    if(s == "float" || s == "vt_r4") return VT_R4;
    if(s == "double" || s == "vt_r8") return VT_R8;
    if(s == "string" || s == "vt_bstr") return VT_BSTR;
    if(s == "datetime" || s == "vt_date") return VT_DATE;
    return VT_EMPTY;
}

// ---------------- tag store ----------------
struct Tag {
    std::string nameUtf8;
    VARTYPE targetType;
    bool writable;
    VARIANT value;
    WORD quality;
    FILETIME ts;
    Tag() : targetType(VT_EMPTY), writable(false), quality(OPC_QUALITY_BAD) {
        VariantInit(&value);
        ts = unixMsToFileTime(gw::nowUnixMs());
    }
    ~Tag() { VariantClear(&value); }
};

static std::mutex g_tagsMtx;
static std::map<std::wstring, Tag*> g_tags;

static VARTYPE canonicalTypeOf(const Tag* t) {
    if(t->targetType != VT_EMPTY) return t->targetType;
    if(t->value.vt != VT_EMPTY && t->value.vt != VT_NULL) return t->value.vt;
    return VT_R8;
}
static DWORD accessOf(const Tag* t) {
    return OPC_READABLE | (t->writable ? OPC_WRITEABLE : 0);
}

static bool makeVariantFromJson(const json& val, const std::string& vtypeRaw, VARIANT& out) {
    VariantInit(&out);
    std::string vt = gw::toLower(gw::trim(vtypeRaw));
    try {
        if(vt == "bool" || vt == "boolean") {
            out.vt = VT_BOOL;
            out.boolVal = val.is_boolean() ? (val.get<bool>() ? VARIANT_TRUE : VARIANT_FALSE)
                                           : (val.is_number() && val.get<double>() != 0.0 ? VARIANT_TRUE : VARIANT_FALSE);
            return true;
        }
        if(vt == "int8") { out.vt = VT_I1; out.cVal = (char)val.get<long long>(); return true; }
        if(vt == "uint8") { out.vt = VT_UI1; out.bVal = (BYTE)val.get<unsigned long long>(); return true; }
        if(vt == "int16") { out.vt = VT_I2; out.iVal = (short)val.get<long long>(); return true; }
        if(vt == "uint16") { out.vt = VT_UI2; out.uiVal = (USHORT)val.get<unsigned long long>(); return true; }
        if(vt == "int32") { out.vt = VT_I4; out.lVal = (long)val.get<long long>(); return true; }
        if(vt == "uint32") { out.vt = VT_UI4; out.ulVal = (ULONG)val.get<unsigned long long>(); return true; }
        if(vt == "int64") { out.vt = VT_I8; out.llVal = val.get<long long>(); return true; }
        if(vt == "uint64") { out.vt = VT_UI8; out.ullVal = val.get<unsigned long long>(); return true; }
        if(vt == "float") { out.vt = VT_R4; out.fltVal = (float)val.get<double>(); return true; }
        if(vt == "double") { out.vt = VT_R8; out.dblVal = val.get<double>(); return true; }
        if(vt == "datetime") {
            out.vt = VT_DATE;
            double ms = val.is_number() ? val.get<double>() : 0.0;
            out.date = ms / 86400000.0 + 25569.0;
            return true;
        }
        if(vt == "string" || vt == "bytestring") {
            std::string s = val.is_string() ? val.get<std::string>() : val.dump();
            out.vt = VT_BSTR;
            out.bstrVal = allocBstr(gw::utf8ToWide(s));
            return out.bstrVal != NULL;
        }
        // fallback by JSON value type
        if(val.is_boolean()) {
            out.vt = VT_BOOL;
            out.boolVal = val.get<bool>() ? VARIANT_TRUE : VARIANT_FALSE;
        } else if(val.is_string()) {
            out.vt = VT_BSTR;
            out.bstrVal = allocBstr(gw::utf8ToWide(val.get<std::string>()));
            return out.bstrVal != NULL;
        } else if(val.is_number_unsigned()) {
            out.vt = VT_UI4; out.ulVal = (ULONG)val.get<unsigned long long>();
        } else if(val.is_number_integer()) {
            out.vt = VT_I4; out.lVal = (long)val.get<long long>();
        } else if(val.is_number_float()) {
            out.vt = VT_R8; out.dblVal = val.get<double>();
        } else {
            out.vt = VT_BSTR;
            out.bstrVal = allocBstr(L"");
        }
        return true;
    } catch(...) {
        VariantInit(&out);
        return false;
    }
}

static bool tagSnapshot(const std::wstring& name, VARIANT* outVal, WORD* outQuality,
                        FILETIME* outTs, VARTYPE* outCanon, DWORD* outAccess) {
    std::lock_guard<std::mutex> lk(g_tagsMtx);
    std::map<std::wstring, Tag*>::iterator it = g_tags.find(name);
    if(it == g_tags.end()) return false;
    Tag* t = it->second;
    if(outVal) {
        VariantInit(outVal);
        if(t->value.vt != VT_EMPTY) VariantCopy(outVal, (VARIANT*)&t->value);
    }
    if(outQuality) *outQuality = t->quality;
    if(outTs) *outTs = t->ts;
    if(outCanon) *outCanon = canonicalTypeOf(t);
    if(outAccess) *outAccess = accessOf(t);
    return true;
}

static void setTagUpdate(const std::string& daName, const std::string& vtype, const json& value,
                         int quality, uint64_t tsMs, bool& changed) {
    changed = false;
    std::wstring wname = gw::utf8ToWide(daName);
    VARIANT nv;
    if(!makeVariantFromJson(value, vtype, nv))
        VariantInit(&nv);
    std::lock_guard<std::mutex> lk(g_tagsMtx);
    std::map<std::wstring, Tag*>::iterator it = g_tags.find(wname);
    if(it == g_tags.end()) { VariantClear(&nv); return; }
    Tag* t = it->second;
    if(t->targetType != VT_EMPTY && nv.vt != VT_EMPTY && nv.vt != t->targetType) {
        VARIANT cv;
        VariantInit(&cv);
        if(S_OK == VariantChangeType(&cv, &nv, 0, t->targetType)) {
            VariantClear(&nv);
            nv = cv;
        }
    }
    VariantClear(&t->value);
    t->value = nv;
    t->quality = (WORD)(quality & 0xFFFF);
    t->ts = unixMsToFileTime(tsMs ? tsMs : gw::nowUnixMs());
    changed = true;
}

// ---------------- enumerators / connection point ----------------
class EnumString : public IEnumString {
    LONG ref_;
    std::vector<std::wstring> items_;
    size_t pos_;
public:
    EnumString(const std::vector<std::wstring>& items, size_t pos = 0)
        : ref_(1), items_(items), pos_(pos) {}
    virtual ~EnumString() {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) {
        if(!ppv) return E_POINTER;
        if(guidEq(riid, IID_IUnknown) || guidEq(riid, IID_IEnumString)) {
            *ppv = (IEnumString*)this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() {
        LONG r = InterlockedDecrement(&ref_);
        if(r == 0) delete this;
        return (ULONG)r;
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, LPOLESTR *rgelt, ULONG *pceltFetched) {
        if(!rgelt) return E_POINTER;
        ULONG fetched = 0;
        while(fetched < celt && pos_ < items_.size()) {
            rgelt[fetched] = allocTaskWide(items_[pos_]);
            if(!rgelt[fetched]) break;
            fetched++; pos_++;
        }
        if(pceltFetched) *pceltFetched = fetched;
        return fetched == celt ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) {
        pos_ += celt;
        if(pos_ > items_.size()) pos_ = items_.size();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Reset() { pos_ = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE Clone(IEnumString **ppEnum) {
        if(!ppEnum) return E_POINTER;
        *ppEnum = new EnumString(items_, pos_);
        return S_OK;
    }
};

class ConnectionPoint : public IConnectionPoint {
    LONG ref_;
    std::mutex mtx_;
    std::map<DWORD, IOPCDataCallback*> sinks_;
    DWORD nextCookie_;
    IConnectionPointContainer* container_;
public:
    explicit ConnectionPoint(IConnectionPointContainer* c) : ref_(1), nextCookie_(1), container_(c) {}
    virtual ~ConnectionPoint() {
        for(std::map<DWORD, IOPCDataCallback*>::iterator i = sinks_.begin(); i != sinks_.end(); ++i)
            if(i->second) i->second->Release();
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) {
        if(!ppv) return E_POINTER;
        if(guidEq(riid, IID_IUnknown) || guidEq(riid, IID_IConnectionPoint)) {
            *ppv = (IConnectionPoint*)this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() {
        LONG r = InterlockedDecrement(&ref_);
        if(r == 0) delete this;
        return (ULONG)r;
    }
    HRESULT STDMETHODCALLTYPE GetConnectionInterface(IID *pIID) {
        if(!pIID) return E_POINTER;
        *pIID = IID_IOPCDataCallback;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetConnectionPointContainer(IConnectionPointContainer **ppCPC) {
        if(!ppCPC) return E_POINTER;
        if(!container_) return E_FAIL;
        *ppCPC = container_;
        container_->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Advise(IUnknown *pUnkSink, DWORD *pdwCookie) {
        if(!pUnkSink || !pdwCookie) return E_POINTER;
        IOPCDataCallback *sink = NULL;
        HRESULT hr = pUnkSink->QueryInterface(IID_IOPCDataCallback, (void**)&sink);
        if(FAILED(hr) || !sink) return CONNECT_E_CANNOTCONNECT;
        std::lock_guard<std::mutex> lk(mtx_);
        DWORD cookie = nextCookie_++;
        if(nextCookie_ == 0) nextCookie_ = 1;
        sinks_[cookie] = sink;
        *pdwCookie = cookie;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Unadvise(DWORD dwCookie) {
        std::lock_guard<std::mutex> lk(mtx_);
        std::map<DWORD, IOPCDataCallback*>::iterator it = sinks_.find(dwCookie);
        if(it == sinks_.end()) return CONNECT_E_NOCONNECTION;
        if(it->second) it->second->Release();
        sinks_.erase(it);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumConnections(IEnumConnections **ppEnum) {
        if(ppEnum) *ppEnum = NULL;
        return E_NOTIMPL;
    }
    std::vector<IOPCDataCallback*> snapshotSinks() {
        std::vector<IOPCDataCallback*> out;
        std::lock_guard<std::mutex> lk(mtx_);
        for(std::map<DWORD, IOPCDataCallback*>::iterator i = sinks_.begin(); i != sinks_.end(); ++i) {
            if(i->second) { i->second->AddRef(); out.push_back(i->second); }
        }
        return out;
    }
};

// ---------------- group / server ----------------
struct Group;

struct NotifyItem {
    OPCHANDLE clientHandle;
    std::wstring tagName;
    VARTYPE requestedType;
};

struct Item {
    OPCHANDLE serverHandle;
    OPCHANDLE clientHandle;
    std::wstring tagName;
    bool active;
    VARTYPE requestedType;
};

struct Group : public IOPCItemMgt, public IOPCGroupStateMgt, public IOPCSyncIO,
               public IOPCAsyncIO2, public IConnectionPointContainer {
    LONG refCount;
    std::mutex mtx;
    OPCHANDLE serverHandle;
    OPCHANDLE clientHandle;
    std::wstring name;
    bool active;
    DWORD updateRate;
    LONG timeBias;
    FLOAT deadband;
    DWORD lcid;
    OPCHANDLE nextItemHandle;
    std::map<OPCHANDLE, Item> items;
    ConnectionPoint cp;
    bool asyncEnabled;

    Group(OPCHANDLE sh, LPCWSTR nm, BOOL act, DWORD rate, OPCHANDLE ch, LONG tb, FLOAT db, DWORD lc)
        : refCount(1), serverHandle(sh), clientHandle(ch), active(act != FALSE),
          updateRate(rate ? rate : 100), timeBias(tb), deadband(db), lcid(lc),
          nextItemHandle(1), cp(this), asyncEnabled(true) {
        if(nm) name = nm;
    }
    virtual ~Group() {}
    void deliver(const std::vector<NotifyItem>& list);
    std::vector<NotifyItem> collectLocked(const std::wstring* onlyTag,
        const std::vector<OPCHANDLE>* onlyHandles);

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv);
    ULONG STDMETHODCALLTYPE AddRef() { return (ULONG)InterlockedIncrement(&refCount); }
    ULONG STDMETHODCALLTYPE Release() {
        LONG r = InterlockedDecrement(&refCount);
        if(r == 0) delete this;
        return (ULONG)r;
    }
    // IOPCItemMgt
    HRESULT STDMETHODCALLTYPE AddItems(DWORD dwCount, OPCITEMDEF *pItemArray,
        OPCITEMRESULT **ppAddResults, HRESULT **ppErrors);
    HRESULT STDMETHODCALLTYPE ValidateItems(DWORD dwCount, OPCITEMDEF *pItemArray,
        BOOL bBlobUpdate, OPCITEMRESULT **ppValidationResults, HRESULT **ppErrors);
    HRESULT STDMETHODCALLTYPE RemoveItems(DWORD dwCount, OPCHANDLE *phServer, HRESULT **ppErrors);
    HRESULT STDMETHODCALLTYPE SetActiveState(DWORD dwCount, OPCHANDLE *phServer, BOOL bActive, HRESULT **ppErrors);
    HRESULT STDMETHODCALLTYPE SetClientHandles(DWORD dwCount, OPCHANDLE *phServer, OPCHANDLE *phClient, HRESULT **ppErrors);
    HRESULT STDMETHODCALLTYPE SetDatatypes(DWORD dwCount, OPCHANDLE *phServer, VARTYPE *pRequestedDatatypes, HRESULT **ppErrors);
    HRESULT STDMETHODCALLTYPE CreateEnumerator(REFIID riid, LPUNKNOWN *ppUnk);
    // IOPCGroupStateMgt
    HRESULT STDMETHODCALLTYPE GetState(DWORD *pUpdateRate, BOOL *pActive, LPWSTR *ppName,
        LONG *pTimeBias, FLOAT *pPercentDeadband, DWORD *pLCID, OPCHANDLE *phClientGroup,
        OPCHANDLE *phServerGroup);
    HRESULT STDMETHODCALLTYPE SetState(DWORD *pRequestedUpdateRate, DWORD *pRevisedUpdateRate,
        BOOL *pActive, LONG *pTimeBias, FLOAT *pPercentDeadband, DWORD *pLCID,
        OPCHANDLE *phClientGroup);
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR szName);
    HRESULT STDMETHODCALLTYPE CloneGroup(LPCWSTR szName, REFIID riid, LPUNKNOWN *ppUnk);
    // IOPCSyncIO
    HRESULT STDMETHODCALLTYPE Read(OPCDATASOURCE dwSource, DWORD dwCount,
        OPCHANDLE *phServer, OPCITEMSTATE **ppItemValues, HRESULT **ppErrors);
    HRESULT STDMETHODCALLTYPE Write(DWORD dwCount, OPCHANDLE *phServer,
        VARIANT *pItemValues, HRESULT **ppErrors);
    // IOPCAsyncIO2
    HRESULT STDMETHODCALLTYPE Read(DWORD dwCount, OPCHANDLE *phServer,
        DWORD dwTransactionID, DWORD *pdwCancelID, HRESULT **ppErrors);
    HRESULT STDMETHODCALLTYPE Write(DWORD dwCount, OPCHANDLE *phServer,
        VARIANT *pItemValues, DWORD dwTransactionID, DWORD *pdwCancelID, HRESULT **ppErrors);
    HRESULT STDMETHODCALLTYPE Refresh2(OPCDATASOURCE dwSource, DWORD dwTransactionID, DWORD *pdwCancelID);
    HRESULT STDMETHODCALLTYPE Cancel2(DWORD dwCancelID);
    HRESULT STDMETHODCALLTYPE SetEnable(BOOL bEnable);
    HRESULT STDMETHODCALLTYPE GetEnable(BOOL *pbEnable);
    // IConnectionPointContainer
    HRESULT STDMETHODCALLTYPE FindConnectionPoint(REFIID riid, IConnectionPoint **ppCP);
    HRESULT STDMETHODCALLTYPE EnumConnectionPoints(IEnumConnectionPoints **ppEnum);
};

static std::mutex g_groupsMtx;
static std::map<OPCHANDLE, Group*> g_groups;
static OPCHANDLE g_nextGroupHandle = 1;
static std::atomic<bool> g_running(true);
static std::atomic<long> g_factoryLocks(0);
static std::atomic<long> g_serverObjects(0);
static FILETIME g_startTime;

static void notifyTagChanged(const std::wstring& wname) {
    std::vector<Group*> groups;
    {
        std::lock_guard<std::mutex> lk(g_groupsMtx);
        for(std::map<OPCHANDLE, Group*>::iterator i = g_groups.begin(); i != g_groups.end(); ++i) {
            i->second->AddRef();
            groups.push_back(i->second);
        }
    }
    for(size_t k = 0; k < groups.size(); k++) {
        Group* g = groups[k];
        std::vector<NotifyItem> list;
        {
            std::lock_guard<std::mutex> lk(g->mtx);
            list = g->collectLocked(&wname, NULL);
        }
        if(!list.empty()) g->deliver(list);
        g->Release();
    }
}

void Group::deliver(const std::vector<NotifyItem>& list) {
    if(list.empty()) return;
    std::vector<IOPCDataCallback*> sinks = cp.snapshotSinks();
    if(sinks.empty()) return;
    for(size_t si = 0; si < sinks.size(); si++) {
        IOPCDataCallback* sink = sinks[si];
        DWORD count = (DWORD)list.size();
        std::vector<OPCHANDLE> ch(count, 0);
        std::vector<VARIANT> vals(count);
        std::vector<WORD> quals(count, OPC_QUALITY_BAD);
        std::vector<FILETIME> times(count);
        std::vector<HRESULT> errs(count, S_OK);
        FILETIME now = unixMsToFileTime(gw::nowUnixMs());
        for(DWORD i = 0; i < count; i++) {
            VariantInit(&vals[i]);
            ch[i] = list[i].clientHandle;
            times[i] = now;
            VARIANT v; WORD q; FILETIME ts; VARTYPE canon;
            if(!tagSnapshot(list[i].tagName, &v, &q, &ts, &canon, NULL)) {
                errs[i] = OPC_E_UNKNOWNITEMID;
                vals[i].vt = VT_EMPTY;
                quals[i] = OPC_QUALITY_BAD;
                continue;
            }
            times[i] = ts;
            quals[i] = q;
            if(list[i].requestedType != VT_EMPTY && v.vt != VT_EMPTY && v.vt != list[i].requestedType) {
                VARIANT cv; VariantInit(&cv);
                if(S_OK == VariantChangeType(&cv, &v, 0, list[i].requestedType)) {
                    VariantClear(&v); v = cv;
                }
            }
            vals[i] = v;
        }
        sink->OnDataChange(0, serverHandle, S_OK, S_OK, count,
            count ? &ch[0] : NULL, count ? &vals[0] : NULL,
            count ? &quals[0] : NULL, count ? &times[0] : NULL, count ? &errs[0] : NULL);
        for(DWORD i = 0; i < count; i++) VariantClear(&vals[i]);
        sink->Release();
    }
}

std::vector<NotifyItem> Group::collectLocked(const std::wstring* onlyTag,
        const std::vector<OPCHANDLE>* onlyHandles) {
    std::vector<NotifyItem> out;
    for(std::map<OPCHANDLE, Item>::iterator it = items.begin(); it != items.end(); ++it) {
        Item& itm = it->second;
        if(!itm.active || !active) continue;
        if(onlyTag && itm.tagName != *onlyTag) continue;
        if(onlyHandles) {
            bool found = false;
            for(size_t i = 0; i < onlyHandles->size(); i++) if((*onlyHandles)[i] == itm.serverHandle) { found = true; break; }
            if(!found) continue;
        }
        NotifyItem ni;
        ni.clientHandle = itm.clientHandle;
        ni.tagName = itm.tagName;
        ni.requestedType = itm.requestedType;
        out.push_back(ni);
    }
    return out;
}

HRESULT Group::QueryInterface(REFIID riid, void **ppv) {
    if(!ppv) return E_POINTER;
    if(guidEq(riid, IID_IUnknown) || guidEq(riid, IID_IOPCItemMgt))
        *ppv = static_cast<IOPCItemMgt*>(this);
    else if(guidEq(riid, IID_IOPCGroupStateMgt))
        *ppv = static_cast<IOPCGroupStateMgt*>(this);
    else if(guidEq(riid, IID_IOPCSyncIO))
        *ppv = static_cast<IOPCSyncIO*>(this);
    else if(guidEq(riid, IID_IOPCAsyncIO2))
        *ppv = static_cast<IOPCAsyncIO2*>(this);
    else if(guidEq(riid, IID_IConnectionPointContainer))
        *ppv = static_cast<IConnectionPointContainer*>(this);
    else { *ppv = NULL; return E_NOINTERFACE; }
    AddRef();
    return S_OK;
}

HRESULT Group::AddItems(DWORD dwCount, OPCITEMDEF *pItemArray,
        OPCITEMRESULT **ppAddResults, HRESULT **ppErrors) {
    if(!ppAddResults || !ppErrors) return E_POINTER;
    *ppAddResults = NULL; *ppErrors = NULL;
    if(dwCount > 0 && !pItemArray) return E_INVALIDARG;
    OPCITEMRESULT *res = (OPCITEMRESULT*)CoTaskMemAlloc(sizeof(OPCITEMRESULT) * (dwCount ? dwCount : 1));
    if(!res) return E_OUTOFMEMORY;
    memset(res, 0, sizeof(OPCITEMRESULT) * (dwCount ? dwCount : 1));
    HRESULT *errs = NULL;
    if(FAILED(allocErrors(dwCount, &errs))) { CoTaskMemFree(res); return E_OUTOFMEMORY; }
    std::vector<OPCHANDLE> activated;
    {
        std::lock_guard<std::mutex> lk(mtx);
        for(DWORD i = 0; i < dwCount; i++) {
            const wchar_t* itemId = pItemArray[i].szItemID;
            VARTYPE canon = VT_EMPTY; DWORD access = 0;
            bool ok = false;
            if(itemId) {
                std::wstring wn(itemId);
                std::lock_guard<std::mutex> tlk(g_tagsMtx);
                std::map<std::wstring, Tag*>::iterator ti = g_tags.find(wn);
                if(ti != g_tags.end()) {
                    ok = true;
                    canon = canonicalTypeOf(ti->second);
                    access = accessOf(ti->second);
                }
            }
            if(!ok) {
                res[i].hServer = 0;
                res[i].vtCanonicalDataType = VT_EMPTY;
                res[i].dwAccessRights = 0;
                res[i].dwBlobSize = 0;
                res[i].pBlob = NULL;
                errs[i] = OPC_E_UNKNOWNITEMID;
                continue;
            }
            Item itm;
            itm.serverHandle = nextItemHandle++;
            itm.clientHandle = pItemArray[i].hClient;
            itm.tagName = itemId ? itemId : L"";
            itm.active = pItemArray[i].bActive != FALSE;
            itm.requestedType = pItemArray[i].vtRequestedDataType;
            items[itm.serverHandle] = itm;
            res[i].hServer = itm.serverHandle;
            res[i].vtCanonicalDataType = (itm.requestedType != VT_EMPTY) ? itm.requestedType : canon;
            res[i].dwAccessRights = access;
            res[i].dwBlobSize = 0;
            res[i].pBlob = NULL;
            errs[i] = S_OK;
            if(itm.active) activated.push_back(itm.serverHandle);
        }
    }
    *ppAddResults = res; *ppErrors = errs;
    if(!activated.empty()) {
        std::vector<NotifyItem> list;
        {
            std::lock_guard<std::mutex> lk(mtx);
            list = collectLocked(NULL, &activated);
        }
        deliver(list);
    }
    return S_OK;
}

HRESULT Group::ValidateItems(DWORD dwCount, OPCITEMDEF *pItemArray, BOOL,
        OPCITEMRESULT **ppValidationResults, HRESULT **ppErrors) {
    if(!ppValidationResults || !ppErrors) return E_POINTER;
    *ppValidationResults = NULL; *ppErrors = NULL;
    if(dwCount > 0 && !pItemArray) return E_INVALIDARG;
    OPCITEMRESULT *res = (OPCITEMRESULT*)CoTaskMemAlloc(sizeof(OPCITEMRESULT) * (dwCount ? dwCount : 1));
    if(!res) return E_OUTOFMEMORY;
    memset(res, 0, sizeof(OPCITEMRESULT) * (dwCount ? dwCount : 1));
    HRESULT *errs = NULL;
    if(FAILED(allocErrors(dwCount, &errs))) { CoTaskMemFree(res); return E_OUTOFMEMORY; }
    {
        std::lock_guard<std::mutex> lk(g_tagsMtx);
        for(DWORD i = 0; i < dwCount; i++) {
            const wchar_t* itemId = pItemArray[i].szItemID;
            std::map<std::wstring, Tag*>::iterator ti = g_tags.end();
            if(itemId) ti = g_tags.find(std::wstring(itemId));
            if(ti == g_tags.end()) {
                errs[i] = OPC_E_UNKNOWNITEMID;
                continue;
            }
            res[i].hServer = 0;
            res[i].vtCanonicalDataType = canonicalTypeOf(ti->second);
            res[i].dwAccessRights = accessOf(ti->second);
            res[i].dwBlobSize = 0;
            res[i].pBlob = NULL;
            errs[i] = S_OK;
        }
    }
    *ppValidationResults = res; *ppErrors = errs;
    return S_OK;
}

HRESULT Group::RemoveItems(DWORD dwCount, OPCHANDLE *phServer, HRESULT **ppErrors) {
    if(!ppErrors) return E_POINTER;
    *ppErrors = NULL;
    HRESULT *errs = NULL;
    if(FAILED(allocErrors(dwCount, &errs))) return E_OUTOFMEMORY;
    std::lock_guard<std::mutex> lk(mtx);
    for(DWORD i = 0; i < dwCount; i++) {
        std::map<OPCHANDLE, Item>::iterator it = items.find(phServer[i]);
        if(it == items.end()) { errs[i] = OPC_E_INVALIDHANDLE; continue; }
        items.erase(it);
        errs[i] = S_OK;
    }
    *ppErrors = errs;
    return S_OK;
}

HRESULT Group::SetActiveState(DWORD dwCount, OPCHANDLE *phServer, BOOL bActive, HRESULT **ppErrors) {
    if(!ppErrors) return E_POINTER;
    *ppErrors = NULL;
    HRESULT *errs = NULL;
    if(FAILED(allocErrors(dwCount, &errs))) return E_OUTOFMEMORY;
    std::vector<OPCHANDLE> changed;
    {
        std::lock_guard<std::mutex> lk(mtx);
        for(DWORD i = 0; i < dwCount; i++) {
            std::map<OPCHANDLE, Item>::iterator it = items.find(phServer[i]);
            if(it == items.end()) { errs[i] = OPC_E_INVALIDHANDLE; continue; }
            it->second.active = bActive != FALSE;
            if(bActive) changed.push_back(phServer[i]);
            errs[i] = S_OK;
        }
    }
    *ppErrors = errs;
    if(!changed.empty()) {
        std::vector<NotifyItem> list;
        {
            std::lock_guard<std::mutex> lk(mtx);
            list = collectLocked(NULL, &changed);
        }
        deliver(list);
    }
    return S_OK;
}

HRESULT Group::SetClientHandles(DWORD dwCount, OPCHANDLE *phServer, OPCHANDLE *phClient, HRESULT **ppErrors) {
    if(!ppErrors) return E_POINTER;
    *ppErrors = NULL;
    HRESULT *errs = NULL;
    if(FAILED(allocErrors(dwCount, &errs))) return E_OUTOFMEMORY;
    std::lock_guard<std::mutex> lk(mtx);
    for(DWORD i = 0; i < dwCount; i++) {
        std::map<OPCHANDLE, Item>::iterator it = items.find(phServer[i]);
        if(it == items.end()) { errs[i] = OPC_E_INVALIDHANDLE; continue; }
        it->second.clientHandle = phClient[i];
        errs[i] = S_OK;
    }
    *ppErrors = errs;
    return S_OK;
}

HRESULT Group::SetDatatypes(DWORD dwCount, OPCHANDLE *phServer, VARTYPE *pRequestedDatatypes, HRESULT **ppErrors) {
    if(!ppErrors) return E_POINTER;
    *ppErrors = NULL;
    HRESULT *errs = NULL;
    if(FAILED(allocErrors(dwCount, &errs))) return E_OUTOFMEMORY;
    std::lock_guard<std::mutex> lk(mtx);
    for(DWORD i = 0; i < dwCount; i++) {
        std::map<OPCHANDLE, Item>::iterator it = items.find(phServer[i]);
        if(it == items.end()) { errs[i] = OPC_E_INVALIDHANDLE; continue; }
        VARTYPE vt = pRequestedDatatypes[i];
        if(vt != VT_EMPTY && vt != VT_BOOL && vt != VT_I1 && vt != VT_UI1 && vt != VT_I2 &&
           vt != VT_UI2 && vt != VT_I4 && vt != VT_UI4 && vt != VT_I8 && vt != VT_UI8 &&
           vt != VT_R4 && vt != VT_R8 && vt != VT_BSTR && vt != VT_DATE) {
            errs[i] = OPC_E_BADTYPE; continue;
        }
        it->second.requestedType = vt;
        errs[i] = S_OK;
    }
    *ppErrors = errs;
    return S_OK;
}

HRESULT Group::CreateEnumerator(REFIID, LPUNKNOWN *ppUnk) {
    if(ppUnk) *ppUnk = NULL;
    return E_NOTIMPL;
}

HRESULT Group::GetState(DWORD *pUpdateRate, BOOL *pActive, LPWSTR *ppName,
        LONG *pTimeBias, FLOAT *pPercentDeadband, DWORD *pLCID, OPCHANDLE *phClientGroup,
        OPCHANDLE *phServerGroup) {
    std::lock_guard<std::mutex> lk(mtx);
    if(pUpdateRate) *pUpdateRate = updateRate;
    if(pActive) *pActive = active ? TRUE : FALSE;
    if(ppName) *ppName = allocTaskWide(name);
    if(pTimeBias) *pTimeBias = timeBias;
    if(pPercentDeadband) *pPercentDeadband = deadband;
    if(pLCID) *pLCID = lcid;
    if(phClientGroup) *phClientGroup = clientHandle;
    if(phServerGroup) *phServerGroup = serverHandle;
    return S_OK;
}

HRESULT Group::SetState(DWORD *pRequestedUpdateRate, DWORD *pRevisedUpdateRate,
        BOOL *pActive, LONG *pTimeBias, FLOAT *pPercentDeadband, DWORD *pLCID,
        OPCHANDLE *phClientGroup) {
    bool becameActive = false;
    {
        std::lock_guard<std::mutex> lk(mtx);
        if(pRequestedUpdateRate) {
            updateRate = *pRequestedUpdateRate ? *pRequestedUpdateRate : 100;
            if(pRevisedUpdateRate) *pRevisedUpdateRate = updateRate;
        } else if(pRevisedUpdateRate) {
            *pRevisedUpdateRate = updateRate;
        }
        if(pActive) {
            bool na = *pActive != FALSE;
            if(na && !active) becameActive = true;
            active = na;
        }
        if(pTimeBias) timeBias = *pTimeBias;
        if(pPercentDeadband) deadband = *pPercentDeadband;
        if(pLCID) lcid = *pLCID;
        if(phClientGroup) clientHandle = *phClientGroup;
    }
    if(becameActive) {
        std::vector<NotifyItem> list;
        {
            std::lock_guard<std::mutex> lk(mtx);
            list = collectLocked(NULL, NULL);
        }
        deliver(list);
    }
    return S_OK;
}

HRESULT Group::SetName(LPCWSTR szName) {
    if(!szName) return E_INVALIDARG;
    std::lock_guard<std::mutex> lk(mtx);
    name = szName;
    return S_OK;
}

HRESULT Group::CloneGroup(LPCWSTR, REFIID, LPUNKNOWN *ppUnk) {
    if(ppUnk) *ppUnk = NULL;
    return E_NOTIMPL;
}

HRESULT Group::Read(OPCDATASOURCE, DWORD dwCount, OPCHANDLE *phServer,
        OPCITEMSTATE **ppItemValues, HRESULT **ppErrors) {
    if(!ppItemValues || !ppErrors) return E_POINTER;
    *ppItemValues = NULL; *ppErrors = NULL;
    if(dwCount > 0 && !phServer) return E_INVALIDARG;
    OPCITEMSTATE *states = (OPCITEMSTATE*)CoTaskMemAlloc(sizeof(OPCITEMSTATE) * (dwCount ? dwCount : 1));
    if(!states) return E_OUTOFMEMORY;
    memset(states, 0, sizeof(OPCITEMSTATE) * (dwCount ? dwCount : 1));
    for(DWORD i = 0; i < dwCount; i++) VariantInit(&states[i].vDataValue);
    HRESULT *errs = NULL;
    if(FAILED(allocErrors(dwCount, &errs))) {
        for(DWORD i = 0; i < dwCount; i++) VariantClear(&states[i].vDataValue);
        CoTaskMemFree(states); return E_OUTOFMEMORY;
    }
    {
        std::lock_guard<std::mutex> lk(mtx);
        for(DWORD i = 0; i < dwCount; i++) {
            std::map<OPCHANDLE, Item>::iterator it = items.find(phServer[i]);
            if(it == items.end()) { errs[i] = OPC_E_INVALIDHANDLE; continue; }
            Item& itm = it->second;
            states[i].hClient = itm.clientHandle;
            states[i].wReserved = 0;
            VARIANT v; WORD q; FILETIME ts; VARTYPE canon;
            if(!tagSnapshot(itm.tagName, &v, &q, &ts, &canon, NULL)) {
                errs[i] = OPC_E_UNKNOWNITEMID;
                states[i].wQuality = OPC_QUALITY_BAD;
                states[i].ftTimeStamp = unixMsToFileTime(gw::nowUnixMs());
                continue;
            }
            if(itm.requestedType != VT_EMPTY && v.vt != VT_EMPTY && v.vt != itm.requestedType) {
                VARIANT cv; VariantInit(&cv);
                if(S_OK == VariantChangeType(&cv, &v, 0, itm.requestedType)) { VariantClear(&v); v = cv; }
            }
            states[i].vDataValue = v;
            states[i].wQuality = q;
            states[i].ftTimeStamp = ts;
            errs[i] = S_OK;
        }
    }
    *ppItemValues = states; *ppErrors = errs;
    return S_OK;
}

HRESULT Group::Write(DWORD dwCount, OPCHANDLE *phServer, VARIANT *pItemValues, HRESULT **ppErrors) {
    if(!ppErrors) return E_POINTER;
    *ppErrors = NULL;
    HRESULT *errs = NULL;
    if(FAILED(allocErrors(dwCount, &errs))) return E_OUTOFMEMORY;
    std::vector<std::wstring> changedTags;
    {
        std::lock_guard<std::mutex> lk(mtx);
        for(DWORD i = 0; i < dwCount; i++) {
            std::map<OPCHANDLE, Item>::iterator it = items.find(phServer[i]);
            if(it == items.end()) { errs[i] = OPC_E_INVALIDHANDLE; continue; }
            Item& itm = it->second;
            std::lock_guard<std::mutex> tlk(g_tagsMtx);
            std::map<std::wstring, Tag*>::iterator ti = g_tags.find(itm.tagName);
            if(ti == g_tags.end()) { errs[i] = OPC_E_UNKNOWNITEMID; continue; }
            Tag* t = ti->second;
            if(!t->writable) { errs[i] = E_ACCESSDENIED; continue; }
            VARIANT nv; VariantInit(&nv);
            if(FAILED(VariantCopy(&nv, &pItemValues[i]))) { errs[i] = E_OUTOFMEMORY; continue; }
            if(t->targetType != VT_EMPTY && nv.vt != VT_EMPTY && nv.vt != t->targetType) {
                VARIANT cv; VariantInit(&cv);
                if(S_OK == VariantChangeType(&cv, &nv, 0, t->targetType)) { VariantClear(&nv); nv = cv; }
                else { VariantClear(&nv); errs[i] = E_INVALIDARG; continue; }
            }
            VariantClear(&t->value);
            t->value = nv;
            t->quality = OPC_QUALITY_GOOD;
            t->ts = unixMsToFileTime(gw::nowUnixMs());
            changedTags.push_back(itm.tagName);
            errs[i] = S_OK;
        }
    }
    *ppErrors = errs;
    for(size_t i = 0; i < changedTags.size(); i++) notifyTagChanged(changedTags[i]);
    return S_OK;
}

HRESULT Group::Read(DWORD dwCount, OPCHANDLE *phServer, DWORD,
        DWORD *pdwCancelID, HRESULT **ppErrors) {
    if(!ppErrors) return E_POINTER;
    *ppErrors = NULL;
    if(pdwCancelID) *pdwCancelID = 0;
    if(!asyncEnabled) return E_FAIL;
    HRESULT *errs = NULL;
    if(FAILED(allocErrors(dwCount, &errs))) return E_OUTOFMEMORY;
    std::vector<NotifyItem> list;
    {
        std::lock_guard<std::mutex> lk(mtx);
        for(DWORD i = 0; i < dwCount; i++) {
            std::map<OPCHANDLE, Item>::iterator it = items.find(phServer[i]);
            if(it == items.end()) { errs[i] = OPC_E_INVALIDHANDLE; continue; }
            NotifyItem ni; ni.clientHandle = it->second.clientHandle;
            ni.tagName = it->second.tagName; ni.requestedType = it->second.requestedType;
            list.push_back(ni); errs[i] = S_OK;
        }
    }
    *ppErrors = errs;
    if(list.empty()) return S_OK;
    std::vector<IOPCDataCallback*> sinks = cp.snapshotSinks();
    for(size_t si = 0; si < sinks.size(); si++) {
        IOPCDataCallback* sink = sinks[si];
        DWORD count = (DWORD)list.size();
        std::vector<OPCHANDLE> ch(count, 0);
        std::vector<VARIANT> vals(count);
        std::vector<WORD> quals(count, OPC_QUALITY_BAD);
        std::vector<FILETIME> times(count);
        std::vector<HRESULT> rerrs(count, S_OK);
        FILETIME now = unixMsToFileTime(gw::nowUnixMs());
        for(DWORD i = 0; i < count; i++) {
            VariantInit(&vals[i]); ch[i] = list[i].clientHandle; times[i] = now;
            VARIANT v; WORD q; FILETIME ts; VARTYPE canon;
            if(!tagSnapshot(list[i].tagName, &v, &q, &ts, &canon, NULL)) {
                rerrs[i] = OPC_E_UNKNOWNITEMID; continue;
            }
            if(list[i].requestedType != VT_EMPTY && v.vt != VT_EMPTY && v.vt != list[i].requestedType) {
                VARIANT cv; VariantInit(&cv);
                if(S_OK == VariantChangeType(&cv, &v, 0, list[i].requestedType)) { VariantClear(&v); v = cv; }
            }
            vals[i] = v; quals[i] = q; times[i] = ts;
        }
        sink->OnReadComplete(0, serverHandle, S_OK, S_OK, count,
            count ? &ch[0] : NULL, count ? &vals[0] : NULL,
            count ? &quals[0] : NULL, count ? &times[0] : NULL, count ? &rerrs[0] : NULL);
        for(DWORD i = 0; i < count; i++) VariantClear(&vals[i]);
        sink->Release();
    }
    return S_OK;
}

HRESULT Group::Write(DWORD dwCount, OPCHANDLE *phServer, VARIANT *pItemValues,
        DWORD, DWORD *pdwCancelID, HRESULT **ppErrors) {
    if(pdwCancelID) *pdwCancelID = 0;
    HRESULT *errs = NULL;
    HRESULT hr = Write(dwCount, phServer, pItemValues, &errs);
    if(FAILED(hr)) return hr;
    *ppErrors = errs;
    if(!asyncEnabled) return S_OK;
    std::vector<IOPCDataCallback*> sinks = cp.snapshotSinks();
    std::vector<OPCHANDLE> ch(dwCount);
    {
        std::lock_guard<std::mutex> lk(mtx);
        for(DWORD i = 0; i < dwCount; i++) {
            std::map<OPCHANDLE, Item>::iterator it = items.find(phServer[i]);
            ch[i] = (it != items.end()) ? it->second.clientHandle : 0;
        }
    }
    for(size_t si = 0; si < sinks.size(); si++) {
        sinks[si]->OnWriteComplete(0, serverHandle, S_OK, dwCount,
            dwCount ? &ch[0] : NULL, dwCount ? errs : NULL);
        sinks[si]->Release();
    }
    return S_OK;
}

HRESULT Group::Refresh2(OPCDATASOURCE, DWORD, DWORD *pdwCancelID) {
    if(pdwCancelID) *pdwCancelID = 0;
    std::vector<NotifyItem> list;
    {
        std::lock_guard<std::mutex> lk(mtx);
        list = collectLocked(NULL, NULL);
    }
    deliver(list);
    return S_OK;
}
HRESULT Group::Cancel2(DWORD) { return S_OK; }
HRESULT Group::SetEnable(BOOL bEnable) { asyncEnabled = bEnable != FALSE; return S_OK; }
HRESULT Group::GetEnable(BOOL *pbEnable) {
    if(!pbEnable) return E_POINTER;
    *pbEnable = asyncEnabled ? TRUE : FALSE;
    return S_OK;
}
HRESULT Group::FindConnectionPoint(REFIID riid, IConnectionPoint **ppCP) {
    if(!ppCP) return E_POINTER;
    if(guidEq(riid, IID_IOPCDataCallback)) {
        cp.AddRef();
        *ppCP = &cp;
        return S_OK;
    }
    *ppCP = NULL;
    return CONNECT_E_NOCONNECTION;
}
HRESULT Group::EnumConnectionPoints(IEnumConnectionPoints **ppEnum) {
    if(ppEnum) *ppEnum = NULL;
    return E_NOTIMPL;
}

// ---------------- DaServer ----------------
struct DaServer : public IOPCServer, public IOPCCommon, public IOPCBrowseServerAddressSpace {
    LONG refCount;
    LCID lcid;
    std::wstring clientName;
    std::mutex stateMtx;
    DaServer() : refCount(1), lcid(0x0409) { g_serverObjects++; }
    virtual ~DaServer() { g_serverObjects--; }
    std::string errorString(HRESULT hr);

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) {
        if(!ppv) return E_POINTER;
        if(guidEq(riid, IID_IUnknown) || guidEq(riid, IID_IOPCServer))
            *ppv = static_cast<IOPCServer*>(this);
        else if(guidEq(riid, IID_IOPCCommon))
            *ppv = static_cast<IOPCCommon*>(this);
        else if(guidEq(riid, IID_IOPCBrowseServerAddressSpace))
            *ppv = static_cast<IOPCBrowseServerAddressSpace*>(this);
        else { *ppv = NULL; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() { return (ULONG)InterlockedIncrement(&refCount); }
    ULONG STDMETHODCALLTYPE Release() {
        LONG r = InterlockedDecrement(&refCount);
        if(r == 0) delete this;
        return (ULONG)r;
    }
    // IOPCServer
    HRESULT STDMETHODCALLTYPE AddGroup(LPCWSTR szName, BOOL bActive,
        DWORD dwRequestedUpdateRate, OPCHANDLE hClientGroup, LONG *pTimeBias,
        FLOAT *pPercentDeadband, DWORD dwLCID, OPCHANDLE *phServerGroup,
        DWORD *pRevisedUpdateRate, REFIID riid, LPUNKNOWN *ppUnk);
    HRESULT STDMETHODCALLTYPE GetErrorString(HRESULT dwError, LCID dwLocale, LPWSTR *ppString);
    HRESULT STDMETHODCALLTYPE GetGroupByName(LPCWSTR szName, REFIID riid, LPUNKNOWN *ppUnk);
    HRESULT STDMETHODCALLTYPE GetStatus(OPCSERVERSTATUS **ppServerStatus);
    HRESULT STDMETHODCALLTYPE RemoveGroup(OPCHANDLE hServerGroup, BOOL bForce);
    HRESULT STDMETHODCALLTYPE CreateGroupEnumerator(OPCENUMSCOPE dwScope, REFIID riid, LPUNKNOWN *ppUnk);
    // IOPCCommon
    HRESULT STDMETHODCALLTYPE SetLocaleID(LCID dwLcid);
    HRESULT STDMETHODCALLTYPE GetLocaleID(LCID *pdwLcid);
    HRESULT STDMETHODCALLTYPE QueryAvailableLocaleIDs(DWORD *pdwCount, LCID **pdwLcid);
    HRESULT STDMETHODCALLTYPE GetErrorString(HRESULT dwError, LPWSTR *ppString);
    HRESULT STDMETHODCALLTYPE SetClientName(LPCWSTR szClientName);
    // IOPCBrowseServerAddressSpace
    HRESULT STDMETHODCALLTYPE QueryOrganization(OPCNAMESPACETYPE *pNameSpaceType);
    HRESULT STDMETHODCALLTYPE ChangeBrowsePosition(OPCBROWSEDIRECTION dwBrowseDirection, LPCWSTR szString);
    HRESULT STDMETHODCALLTYPE BrowseOPCItemIDs(OPCBROWSETYPE dwBrowseFilterType,
        LPCWSTR szFilterCriteria, VARTYPE vtDataTypeFilter, DWORD dwAccessRightsFilter,
        IEnumString **ppIEnumString);
    HRESULT STDMETHODCALLTYPE GetItemID(LPCWSTR szItemDataID, LPWSTR *szItemID);
    HRESULT STDMETHODCALLTYPE BrowseAccessPaths(LPCWSTR szItemID, IEnumString **ppIEnumString);
};

static bool wildcardMatch(const wchar_t* pat, const wchar_t* str) {
    if(!pat || !*pat) return true;
    while(*pat) {
        if(*pat == L'*') {
            pat++;
            if(!*pat) return true;
            while(*str) { if(wildcardMatch(pat, str)) return true; str++; }
            return wildcardMatch(pat, str);
        } else if(*pat == L'?') {
            if(!*str) return false;
            pat++; str++;
        } else {
            wchar_t a = *pat, b = *str;
            if(a >= L'A' && a <= L'Z') a = (wchar_t)(a - L'A' + L'a');
            if(b >= L'A' && b <= L'Z') b = (wchar_t)(b - L'A' + L'a');
            if(a != b) return false;
            pat++; str++;
        }
    }
    return *str == 0;
}

HRESULT DaServer::AddGroup(LPCWSTR szName, BOOL bActive, DWORD dwRequestedUpdateRate,
        OPCHANDLE hClientGroup, LONG *pTimeBias, FLOAT *pPercentDeadband, DWORD dwLCID,
        OPCHANDLE *phServerGroup, DWORD *pRevisedUpdateRate, REFIID riid, LPUNKNOWN *ppUnk) {
    if(!ppUnk) return E_POINTER;
    *ppUnk = NULL;
    if(!szName) return E_INVALIDARG;
    OPCHANDLE handle;
    {
        std::lock_guard<std::mutex> lk(g_groupsMtx);
        handle = g_nextGroupHandle++;
        if(g_nextGroupHandle == 0) g_nextGroupHandle = 1;
    }
    Group* g = new Group(handle, szName, bActive, dwRequestedUpdateRate, hClientGroup,
                         pTimeBias ? *pTimeBias : 0, pPercentDeadband ? *pPercentDeadband : 0.0f,
                         dwLCID ? dwLCID : 0x0409);
    {
        std::lock_guard<std::mutex> lk(g_groupsMtx);
        g_groups[handle] = g; // registry holds one ref
    }
    HRESULT hr = g->QueryInterface(riid, (void**)ppUnk); // adds one ref for caller
    if(FAILED(hr)) {
        std::lock_guard<std::mutex> lk(g_groupsMtx);
        g_groups.erase(handle);
        g->Release();
        return hr;
    }
    if(phServerGroup) *phServerGroup = handle;
    if(pRevisedUpdateRate) *pRevisedUpdateRate = g->updateRate;
    return S_OK;
}

std::string DaServer::errorString(HRESULT hr) {
    switch(hr) {
        case S_OK: return "The operation completed successfully.";
        case E_FAIL: return "Unspecified failure.";
        case E_INVALIDARG: return "Invalid argument.";
        case E_NOINTERFACE: return "No such interface supported.";
        case E_NOTIMPL: return "Not implemented.";
        case E_OUTOFMEMORY: return "Out of memory.";
        case E_ACCESSDENIED: return "Access denied.";
        case OPC_E_INVALIDHANDLE: return "The item handle is not valid.";
        case OPC_E_UNKNOWNITEMID: return "The item ID is unknown.";
        case OPC_E_BADTYPE: return "The requested data type is not supported.";
        default: {
            char b[64]; snprintf(b, sizeof(b), "Error 0x%08lX", (unsigned long)hr); return b;
        }
    }
}

HRESULT DaServer::GetErrorString(HRESULT dwError, LCID, LPWSTR *ppString) {
    if(!ppString) return E_POINTER;
    *ppString = allocTaskStr(errorString(dwError));
    return *ppString ? S_OK : E_OUTOFMEMORY;
}

HRESULT DaServer::GetErrorString(HRESULT dwError, LPWSTR *ppString) {
    return GetErrorString(dwError, 0, ppString);
}

HRESULT DaServer::GetGroupByName(LPCWSTR szName, REFIID riid, LPUNKNOWN *ppUnk) {
    if(!ppUnk) return E_POINTER;
    *ppUnk = NULL;
    if(!szName) return E_INVALIDARG;
    Group* found = NULL;
    {
        std::lock_guard<std::mutex> lk(g_groupsMtx);
        for(std::map<OPCHANDLE, Group*>::iterator it = g_groups.begin(); it != g_groups.end(); ++it) {
            Group* g = it->second;
            std::lock_guard<std::mutex> glk(g->mtx);
            if(g->name == szName) { g->AddRef(); found = g; break; }
        }
    }
    if(!found) return E_INVALIDARG;
    HRESULT hr = found->QueryInterface(riid, (void**)ppUnk);
    found->Release();
    return hr;
}

HRESULT DaServer::GetStatus(OPCSERVERSTATUS **ppServerStatus) {
    if(!ppServerStatus) return E_POINTER;
    *ppServerStatus = NULL;
    OPCSERVERSTATUS *st = (OPCSERVERSTATUS*)CoTaskMemAlloc(sizeof(OPCSERVERSTATUS));
    if(!st) return E_OUTOFMEMORY;
    memset(st, 0, sizeof(OPCSERVERSTATUS));
    FILETIME now = unixMsToFileTime(gw::nowUnixMs());
    st->ftStartTime = g_startTime;
    st->ftCurrentTime = now;
    st->ftLastUpdateTime = now;
    st->dwServerState = OPC_STATUS_RUNNING;
    {
        std::lock_guard<std::mutex> lk(g_groupsMtx);
        st->dwGroupCount = (DWORD)g_groups.size();
    }
    st->dwBandWidth = 0;
    st->wMajorVersion = 2;
    st->wMinorVersion = 5;
    st->wBuildNumber = 1;
    st->szVendorInfo = allocTaskStr("OpcDaGateway Local OPC DA Server");
    *ppServerStatus = st;
    return S_OK;
}

HRESULT DaServer::RemoveGroup(OPCHANDLE hServerGroup, BOOL) {
    Group* g = NULL;
    {
        std::lock_guard<std::mutex> lk(g_groupsMtx);
        std::map<OPCHANDLE, Group*>::iterator it = g_groups.find(hServerGroup);
        if(it == g_groups.end()) return OPC_E_INVALIDHANDLE;
        g = it->second;
        g_groups.erase(it);
    }
    g->Release(); // registry ref
    return S_OK;
}

HRESULT DaServer::CreateGroupEnumerator(OPCENUMSCOPE, REFIID, LPUNKNOWN *ppUnk) {
    if(ppUnk) *ppUnk = NULL;
    return E_NOTIMPL;
}

HRESULT DaServer::SetLocaleID(LCID dwLcid) {
    if(dwLcid != 0x0409 && dwLcid != 0x0419) return E_INVALIDARG;
    std::lock_guard<std::mutex> lk(stateMtx);
    lcid = dwLcid;
    return S_OK;
}
HRESULT DaServer::GetLocaleID(LCID *pdwLcid) {
    if(!pdwLcid) return E_POINTER;
    std::lock_guard<std::mutex> lk(stateMtx);
    *pdwLcid = lcid;
    return S_OK;
}
HRESULT DaServer::QueryAvailableLocaleIDs(DWORD *pdwCount, LCID **pdwLcid) {
    if(!pdwCount || !pdwLcid) return E_POINTER;
    *pdwCount = 2;
    LCID *p = (LCID*)CoTaskMemAlloc(sizeof(LCID) * 2);
    if(!p) return E_OUTOFMEMORY;
    p[0] = 0x0409; p[1] = 0x0419;
    *pdwLcid = p;
    return S_OK;
}
HRESULT DaServer::SetClientName(LPCWSTR szClientName) {
    std::lock_guard<std::mutex> lk(stateMtx);
    clientName = szClientName ? szClientName : L"";
    return S_OK;
}
HRESULT DaServer::QueryOrganization(OPCNAMESPACETYPE *pNameSpaceType) {
    if(!pNameSpaceType) return E_POINTER;
    *pNameSpaceType = OPC_NS_FLAT;
    return S_OK;
}
HRESULT DaServer::ChangeBrowsePosition(OPCBROWSEDIRECTION, LPCWSTR) {
    return S_OK;
}
HRESULT DaServer::BrowseOPCItemIDs(OPCBROWSETYPE dwBrowseFilterType,
        LPCWSTR szFilterCriteria, VARTYPE vtDataTypeFilter, DWORD dwAccessRightsFilter,
        IEnumString **ppIEnumString) {
    if(!ppIEnumString) return E_POINTER;
    *ppIEnumString = NULL;
    if(dwBrowseFilterType != OPC_FLAT && dwBrowseFilterType != OPC_BRANCH && dwBrowseFilterType != OPC_LEAF)
        return OPC_E_INVALIDFILTER;
    std::vector<std::wstring> names;
    {
        std::lock_guard<std::mutex> lk(g_tagsMtx);
        for(std::map<std::wstring, Tag*>::iterator it = g_tags.begin(); it != g_tags.end(); ++it) {
            Tag* t = it->second;
            if(szFilterCriteria && !wildcardMatch(szFilterCriteria, it->first.c_str())) continue;
            if(vtDataTypeFilter != VT_EMPTY && vtDataTypeFilter != canonicalTypeOf(t)) {
                // allow requested generic numeric mismatch? strict filter per spec
                continue;
            }
            if(dwAccessRightsFilter != 0 && (accessOf(t) & dwAccessRightsFilter) == 0) continue;
            names.push_back(it->first);
        }
    }
    *ppIEnumString = new EnumString(names);
    return S_OK;
}
HRESULT DaServer::GetItemID(LPCWSTR szItemDataID, LPWSTR *szItemID) {
    if(!szItemID) return E_POINTER;
    *szItemID = NULL;
    if(!szItemDataID) return E_INVALIDARG;
    {
        std::lock_guard<std::mutex> lk(g_tagsMtx);
        if(g_tags.find(std::wstring(szItemDataID)) == g_tags.end()) return OPC_E_UNKNOWNITEMID;
    }
    *szItemID = allocTaskWide(szItemDataID);
    return *szItemID ? S_OK : E_OUTOFMEMORY;
}
HRESULT DaServer::BrowseAccessPaths(LPCWSTR, IEnumString **ppIEnumString) {
    if(!ppIEnumString) return E_POINTER;
    std::vector<std::wstring> empty;
    *ppIEnumString = new EnumString(empty);
    return S_OK;
}

// ---------------- class factory ----------------
struct LocalClassFactory : public IClassFactory {
    LONG refCount;
    LocalClassFactory() : refCount(1) {}
    virtual ~LocalClassFactory() {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) {
        if(!ppv) return E_POINTER;
        if(guidEq(riid, IID_IUnknown) || guidEq(riid, IID_IClassFactory)) {
            *ppv = (IClassFactory*)this; AddRef(); return S_OK;
        }
        *ppv = NULL; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() { return (ULONG)InterlockedIncrement(&refCount); }
    ULONG STDMETHODCALLTYPE Release() {
        LONG r = InterlockedDecrement(&refCount);
        if(r == 0) delete this;
        return (ULONG)r;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *pUnkOuter, REFIID riid, void **ppv) {
        if(!ppv) return E_POINTER;
        *ppv = NULL;
        if(pUnkOuter) return CLASS_E_NOAGGREGATION;
        DaServer* s = new DaServer();
        HRESULT hr = s->QueryInterface(riid, ppv);
        s->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) {
        if(fLock) g_factoryLocks++;
        else g_factoryLocks--;
        return S_OK;
    }
};

// ---------------- IPC server ----------------
static std::mutex g_pipeWriteMtx;
static std::atomic<HANDLE> g_clientPipe(INVALID_HANDLE_VALUE);
static std::mutex g_statsMtx;
static bool g_uaConnected = false;

static bool ipcWriteLine(const std::string& line) {
    std::lock_guard<std::mutex> lk(g_pipeWriteMtx);
    HANDLE h = g_clientPipe.load();
    if(h == INVALID_HANDLE_VALUE) return false;
    std::string data = line + "\n";
    size_t off = 0;
    while(off < data.size()) {
        DWORD wr = 0;
        if(!WriteFile(h, data.data() + off, (DWORD)(data.size() - off), &wr, NULL) || wr == 0)
            return false;
        off += wr;
    }
    return true;
}

static void sendAck(const std::string& op, const json& extra = json::object()) {
    json j = extra;
    j["type"] = "ack";
    j["op"] = op;
    ipcWriteLine(j.dump());
}

static bool handleIpcLine(const std::string& line) {
    json j;
    try {
        j = json::parse(line);
    } catch(...) {
        gw::logWarn("LocalDaServer: invalid IPC JSON: " + line);
        return true;
    }
    std::string type = j.value("type", "");
    if(type == "hello") {
        json r;
        r["type"] = "hello_ack";
        r["version"] = 1;
        r["server"] = "OpcDaGateway LocalDaServer";
        ipcWriteLine(r.dump());
    } else if(type == "set_config") {
        std::set<std::wstring> wanted;
        if(j.contains("tags") && j["tags"].is_array()) {
            for(size_t i = 0; i < j["tags"].size(); i++) {
                const json& t = j["tags"][i];
                std::string daName = t.value("daName", "");
                if(daName.empty()) continue;
                std::wstring wname = gw::utf8ToWide(daName);
                wanted.insert(wname);
                std::lock_guard<std::mutex> lk(g_tagsMtx);
                std::map<std::wstring, Tag*>::iterator it = g_tags.find(wname);
                Tag* tag = NULL;
                if(it == g_tags.end()) {
                    tag = new Tag();
                    tag->nameUtf8 = daName;
                    g_tags[wname] = tag;
                } else tag = it->second;
                tag->targetType = varTypeFromName(t.value("daType", "auto"));
                std::string acc = t.value("access", "RO");
                tag->writable = (acc == "RW" || acc == "rw");
            }
        }
        // remove tags no longer configured
        std::vector<std::wstring> toRemove;
        {
            std::lock_guard<std::mutex> lk(g_tagsMtx);
            for(std::map<std::wstring, Tag*>::iterator it = g_tags.begin(); it != g_tags.end(); ++it)
                if(wanted.find(it->first) == wanted.end()) toRemove.push_back(it->first);
            for(size_t i = 0; i < toRemove.size(); i++) {
                std::map<std::wstring, Tag*>::iterator it = g_tags.find(toRemove[i]);
                if(it != g_tags.end()) {
                    Tag* t = it->second;
                    g_tags.erase(it);
                    delete t;
                }
            }
        }
        json extra; extra["count"] = (int)wanted.size();
        sendAck("set_config", extra);
        gw::logInfo("LocalDaServer: config applied, tags=" + std::to_string(wanted.size()));
    } else if(type == "tag_update") {
        std::set<std::string> changedNames;
        if(j.contains("updates") && j["updates"].is_array()) {
            for(size_t i = 0; i < j["updates"].size(); i++) {
                const json& u = j["updates"][i];
                std::string daName = u.value("daName", "");
                if(daName.empty()) continue;
                std::string vtype = u.value("vtype", "string");
                json val = u.contains("value") ? u["value"] : json();
                int quality = u.value("quality", OPC_QUALITY_BAD);
                uint64_t ts = u.value("ts", (uint64_t)0);
                bool changed = false;
                setTagUpdate(daName, vtype, val, quality, ts, changed);
                if(changed) changedNames.insert(daName);
            }
        }
        for(std::set<std::string>::iterator it = changedNames.begin(); it != changedNames.end(); ++it)
            notifyTagChanged(gw::utf8ToWide(*it));
    } else if(type == "status") {
        bool ua = j.value("uaConnected", false);
        {
            std::lock_guard<std::mutex> lk(g_statsMtx);
            g_uaConnected = ua;
        }
        gw::logInfo(std::string("LocalDaServer: UA status ") + (ua ? "connected" : "disconnected"));
    } else if(type == "shutdown") {
        sendAck("shutdown");
        g_running = false;
    } else if(type == "ping") {
        sendAck("ping");
    }
    return true;
}

static void pipeServerThread() {
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    while(g_running) {
        HANDLE h = CreateNamedPipeA(gw::kPipeName(), PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, NULL);
        if(h == INVALID_HANDLE_VALUE) { Sleep(500); continue; }
        BOOL connected = ConnectNamedPipe(h, NULL);
        if(!connected && GetLastError() != ERROR_PIPE_CONNECTED) {
            CloseHandle(h);
            Sleep(200);
            continue;
        }
        g_clientPipe.store(h);
        std::string rbuf;
        while(g_running) {
            HANDLE ch = g_clientPipe.load();
            if(ch == INVALID_HANDLE_VALUE) break;
            DWORD avail = 0;
            if(!PeekNamedPipe(ch, NULL, 0, NULL, &avail, NULL)) break;
            if(avail == 0) { Sleep(20); continue; }
            char tmp[8192];
            DWORD want = avail > (DWORD)sizeof(tmp) ? (DWORD)sizeof(tmp) : avail;
            DWORD rd = 0;
            if(!ReadFile(ch, tmp, want, &rd, NULL) || rd == 0) break;
            rbuf.append(tmp, rd);
            size_t nl;
            while((nl = rbuf.find('\n')) != std::string::npos) {
                std::string line = rbuf.substr(0, nl);
                if(!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);
                rbuf.erase(0, nl + 1);
                if(!line.empty()) handleIpcLine(line);
            }
        }
        g_clientPipe.store(INVALID_HANDLE_VALUE);
        CloseHandle(h);
        gw::logWarn("LocalDaServer: IPC client disconnected");
    }
    CoUninitialize();
}

static void heartbeatThread() {
    while(g_running) {
        Sleep(1500);
        json hb;
        hb["type"] = "heartbeat";
        hb["ts"] = (uint64_t)gw::nowUnixMs();
        ipcWriteLine(hb.dump());
    }
}

// ---------------- registration (machine-wide HKLM; HKCU only by request) ----------------
static const char* kClsidStr = "{7B3A2F10-9C4E-4D6B-A1E2-5F8C3D7E9B21}";
static const char* kProgId = "OpcDaGateway.LocalServer.1";
static const char* kCatOpcDa10 = "{63D5F430-CFE4-11D1-B2C8-0060083BA1FB}";
static const char* kCatOpcDa20 = "{63D5F432-CFE4-11D1-B2C8-0060083BA1FB}";
static LONG g_lastRegError = ERROR_SUCCESS;

#ifndef KEY_WOW64_64KEY
#define KEY_WOW64_64KEY 0x0100
#endif
#ifndef KEY_WOW64_32KEY
#define KEY_WOW64_32KEY 0x0200
#endif

static bool isWow64Process() {
    typedef BOOL (WINAPI *PFN_IsWow64Process)(HANDLE, PBOOL);
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    if(!k32) return false;
    PFN_IsWow64Process fn = (PFN_IsWow64Process)GetProcAddress(k32, "IsWow64Process");
    if(!fn) return false;
    BOOL b = FALSE;
    if(!fn(GetCurrentProcess(), &b)) return false;
    return b != FALSE;
}

static std::vector<REGSAM> regViews() {
    std::vector<REGSAM> v;
    if(isWow64Process()) {
        v.push_back(KEY_WOW64_32KEY);
        v.push_back(KEY_WOW64_64KEY);
    } else {
        v.push_back(0);
    }
    return v;
}

typedef LONG (WINAPI *PFN_RegDeleteKeyExA)(HKEY, LPCSTR, REGSAM, DWORD);

static LONG deleteRegKey(HKEY root, const char* path, REGSAM view) {
    static PFN_RegDeleteKeyExA fn = (PFN_RegDeleteKeyExA)GetProcAddress(
        GetModuleHandleA("advapi32.dll"), "RegDeleteKeyExA");
    if(fn) return fn(root, path, view, 0);
    return RegDeleteKeyA(root, path);
}

static void deleteKeyTree(HKEY root, const char* sub, REGSAM view) {
    std::string path(sub);
    // strip trailing backslash
    while(!path.empty() && path[path.size() - 1] == '\\') path.erase(path.size() - 1);
    HKEY k;
    if(RegOpenKeyExA(root, path.c_str(), 0, KEY_READ | KEY_WRITE | view, &k) != ERROR_SUCCESS) return;
    for(;;) {
        char name[512]; DWORD len = sizeof(name);
        if(RegEnumKeyExA(k, 0, name, &len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        std::string child = path + "\\" + name;
        RegCloseKey(k);
        deleteKeyTree(root, child.c_str(), view);
        if(RegOpenKeyExA(root, path.c_str(), 0, KEY_READ | KEY_WRITE | view, &k) != ERROR_SUCCESS) return;
    }
    RegCloseKey(k);
    deleteRegKey(root, path.c_str(), view);
}

static bool setRegStr(HKEY root, const std::string& sub, const char* name, const std::string& val, REGSAM view) {
    HKEY k;
    LONG r = RegCreateKeyExA(root, sub.c_str(), 0, NULL, 0, KEY_WRITE | view, NULL, &k, NULL);
    if(r != ERROR_SUCCESS) {
        g_lastRegError = r;
        return false;
    }
    r = RegSetValueExA(k, name, 0, REG_SZ, (const BYTE*)val.c_str(), (DWORD)val.size() + 1);
    RegCloseKey(k);
    if(r != ERROR_SUCCESS) g_lastRegError = r;
    return r == ERROR_SUCCESS;
}

static bool createRegKey(HKEY root, const std::string& sub, REGSAM view) {
    HKEY k;
    LONG r = RegCreateKeyExA(root, sub.c_str(), 0, NULL, 0, KEY_WRITE | view, NULL, &k, NULL);
    if(r != ERROR_SUCCESS) {
        g_lastRegError = r;
        return false;
    }
    RegCloseKey(k);
    return true;
}

static bool regKeyExists(HKEY root, const std::string& sub, REGSAM view) {
    HKEY k;
    LONG r = RegOpenKeyExA(root, sub.c_str(), 0, KEY_READ | view, &k);
    if(r != ERROR_SUCCESS) return false;
    RegCloseKey(k);
    return true;
}

static bool queryProxyStubValue(const std::string& sub, REGSAM view) {
    HKEY k;
    if(RegOpenKeyExA(HKEY_LOCAL_MACHINE, sub.c_str(), 0, KEY_READ | view, &k) != ERROR_SUCCESS)
        return false;
    char data[512]; DWORD sz = sizeof(data); DWORD type = 0;
    LONG r = RegQueryValueExA(k, "ProxyStubClsid32", NULL, &type, (LPBYTE)data, &sz);
    bool ok = (r == ERROR_SUCCESS && sz > 1);
    if(!ok) {
        // Some OPC Core Components versions (e.g. 3.0.107) register
        // ProxyStubClsid32 as a subkey with a default string value.
        HKEY sk;
        if(RegOpenKeyExA(k, "ProxyStubClsid32", 0, KEY_READ, &sk) == ERROR_SUCCESS) {
            data[0] = 0; sz = sizeof(data); type = 0;
            r = RegQueryValueExA(sk, NULL, NULL, &type, (LPBYTE)data, &sz);
            ok = (r == ERROR_SUCCESS && sz > 1 && data[0] != 0);
            RegCloseKey(sk);
        }
    }
    RegCloseKey(k);
    return ok;
}

static bool hasProxyStub(REFIID iid) {
    std::string id = guidToStr(iid);
    std::string paths[3] = {
        std::string("SOFTWARE\\Classes\\Interface\\{") + id + "}",
        std::string("SOFTWARE\\WOW6432Node\\Classes\\Interface\\{") + id + "}",
        std::string("SOFTWARE\\Classes\\Wow6432Node\\Interface\\{") + id + "}"
    };
    REGSAM views[3]; size_t nv = 0;
    if(isWow64Process()) {
        views[nv++] = 0;
        views[nv++] = KEY_WOW64_32KEY;
        views[nv++] = KEY_WOW64_64KEY;
    } else {
        views[nv++] = 0;
    }
    for(size_t vi = 0; vi < nv; vi++)
        for(size_t pi = 0; pi < 3; pi++)
            if(queryProxyStubValue(paths[pi], views[vi])) return true;
    return false;
}

static void checkCoreComponents() {
    struct Entry { const IID* iid; const char* name; };
    static const Entry list[] = {
        {&IID_IOPCServer, "IOPCServer"},
        {&IID_IOPCCommon, "IOPCCommon"},
        {&IID_IOPCBrowseServerAddressSpace, "IOPCBrowseServerAddressSpace"},
        {&IID_IOPCItemMgt, "IOPCItemMgt"},
        {&IID_IOPCGroupStateMgt, "IOPCGroupStateMgt"},
        {&IID_IOPCSyncIO, "IOPCSyncIO"},
        {&IID_IOPCAsyncIO2, "IOPCAsyncIO2"},
        {&IID_IOPCDataCallback, "IOPCDataCallback"}
    };
    std::string missing;
    for(size_t i = 0; i < sizeof(list) / sizeof(list[0]); i++) {
        if(!hasProxyStub(*list[i].iid)) {
            if(!missing.empty()) missing += ", ";
            missing += list[i].name;
        }
    }
    if(missing.empty()) {
        printf("OPC Core Components (x86 proxy/stub): OK for all required OPC DA interfaces\n");
    } else {
        printf("WARNING: OPC Core Components (x86) proxy/stub not registered for: %s\n", missing.c_str());
        printf("         Install OPC Core Components Redistributable (x86; for XP use a version supporting XP)\n");
        gw::logWarn("LocalDaServer: OPC Core Components missing proxy/stub for: " + missing);
    }
}

static bool writeRegistration(HKEY root, const std::vector<REGSAM>& views,
                              const std::string& exePath, bool add) {
    std::string clsidPath = std::string("Software\\Classes\\CLSID\\") + kClsidStr;
    std::string progPath = std::string("Software\\Classes\\") + kProgId;
    std::string appIdPath = std::string("Software\\Classes\\AppID\\") + kClsidStr;
    std::string cat10Path = std::string("Software\\Classes\\Component Categories\\") + kCatOpcDa10;
    std::string cat20Path = std::string("Software\\Classes\\Component Categories\\") + kCatOpcDa20;
    std::string impl10Path = clsidPath + "\\Implemented Categories\\" + kCatOpcDa10;
    std::string impl20Path = clsidPath + "\\Implemented Categories\\" + kCatOpcDa20;
    bool ok = true;
    for(size_t i = 0; i < views.size(); i++) {
        REGSAM v = views[i];
        if(!add) {
            deleteKeyTree(root, clsidPath.c_str(), v);
            deleteKeyTree(root, progPath.c_str(), v);
            deleteKeyTree(root, appIdPath.c_str(), v);
            continue;
        }
        bool one = true;
        one &= setRegStr(root, clsidPath, NULL, "OpcDaGateway Local OPC DA Server", v);
        one &= setRegStr(root, clsidPath + "\\LocalServer32", NULL, "\"" + exePath + "\"", v);
        one &= setRegStr(root, clsidPath + "\\ProgID", NULL, kProgId, v);
        one &= setRegStr(root, clsidPath + "\\AppID", NULL, kClsidStr, v);
        one &= createRegKey(root, impl10Path, v);
        one &= createRegKey(root, impl20Path, v);
        one &= setRegStr(root, progPath, NULL, "OpcDaGateway Local OPC DA Server", v);
        one &= setRegStr(root, progPath + "\\CLSID", NULL, kClsidStr, v);
        one &= setRegStr(root, progPath + "\\OPC\\Vendor", NULL, "OpcDaGateway", v);
        one &= setRegStr(root, appIdPath, NULL, "OpcDaGateway Local OPC DA Server", v);
        // OPCEnum enumerates servers by these OPC DA component categories.
        one &= setRegStr(root, cat10Path, NULL, "OPC Data Access Servers Version 1.0", v);
        one &= setRegStr(root, cat20Path, NULL, "OPC Data Access Servers Version 2.0", v);
        if(!one) {
            ok = false;
            if(g_lastRegError == ERROR_SUCCESS) g_lastRegError = ERROR_WRITE_FAULT;
        }
    }
    return ok;
}

static bool registerServer(bool reg, bool perUser) {
    char exe[MAX_PATH * 4];
    DWORD n = GetModuleFileNameA(NULL, exe, sizeof(exe));
    std::string exePath(exe, n);
    std::vector<REGSAM> views = regViews();

    g_lastRegError = ERROR_SUCCESS;
    if(!reg) {
        bool hklmLeft = false;
        if(!perUser) {
            writeRegistration(HKEY_LOCAL_MACHINE, views, exePath, false);
            std::string clsidPath = std::string("Software\\Classes\\CLSID\\") + kClsidStr;
            for(size_t i = 0; i < views.size(); i++)
                if(regKeyExists(HKEY_LOCAL_MACHINE, clsidPath, views[i])) hklmLeft = true;
        }
        writeRegistration(HKEY_CURRENT_USER, views, exePath, false);
        printf("Unregistered CLSID %s from %s (%u registry view%s)\n",
               kClsidStr, perUser ? "HKCU" : "HKLM and HKCU",
               (unsigned)views.size(), views.size() == 1 ? "" : "s");
        if(hklmLeft) {
            printf("WARNING: HKLM registration could not be removed; run as Administrator.\n");
            return false;
        }
        return true;
    }

    // A stale per-user registration would shadow HKLM for the current user.
    writeRegistration(HKEY_CURRENT_USER, views, exePath, false);
    if(perUser) {
        g_lastRegError = ERROR_SUCCESS;
        bool ok = writeRegistration(HKEY_CURRENT_USER, views, exePath, true);
        if(ok) {
            printf("Registered (per-user HKCU): CLSID %s -> %s (%u registry view%s)\n",
                   kClsidStr, exePath.c_str(), (unsigned)views.size(), views.size() == 1 ? "" : "s");
            printf("WARNING: HKCU registration is NOT visible to OPCEnum/Matrikon (they run as LocalSystem).\n");
        } else {
            printf("Register FAILED in HKCU (error %ld)\n", (long)g_lastRegError);
        }
        checkCoreComponents();
        return ok;
    }

    g_lastRegError = ERROR_SUCCESS;
    bool ok = writeRegistration(HKEY_LOCAL_MACHINE, views, exePath, true);
    if(!ok) {
        LONG err = g_lastRegError;
        // Remove partial machine-wide entries, if any.
        writeRegistration(HKEY_LOCAL_MACHINE, views, exePath, false);
        printf("Register FAILED in HKLM (error %ld).\n", (long)err);
        if(err == ERROR_ACCESS_DENIED) {
            printf("Run register-com.cmd as Administrator (right-click -> Run as administrator).\n");
        }
        printf("OPCEnum/Matrikon will NOT see the server with per-user HKCU registration.\n");
        return false;
    }
    printf("Registered (machine-wide HKLM): CLSID %s -> %s (%u registry view%s)\n",
           kClsidStr, exePath.c_str(), (unsigned)views.size(), views.size() == 1 ? "" : "s");
    printf("Implemented Categories: OPC DA 1.0 %s, OPC DA 2.0 %s\n", kCatOpcDa10, kCatOpcDa20);
    checkCoreComponents();
    return true;
}

// ---------------- entry point ----------------
int main(int argc, char** argv) {
    gw::logInit(gw::joinPath(gw::joinPath(gw::exeDir(), "logs"), "localda.log"));
    for(int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if(a == "/regserver" || a == "-regserver" || a == "--regserver") return registerServer(true, false) ? 0 : 1;
        if(a == "/regserver-user" || a == "-regserver-user" || a == "--regserver-user") return registerServer(true, true) ? 0 : 1;
        if(a == "/unregserver" || a == "-unregserver" || a == "--unregserver") return registerServer(false, false) ? 0 : 1;
        if(a == "/unregserver-user" || a == "-unregserver-user" || a == "--unregserver-user") return registerServer(false, true) ? 0 : 1;
    }
    GetSystemTimeAsFileTime(&g_startTime);
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if(FAILED(hr)) {
        gw::logError("LocalDaServer: CoInitializeEx failed");
        return 1;
    }
    g_running = true;
    std::thread pipeThread(pipeServerThread);
    std::thread hbThread(heartbeatThread);
    LocalClassFactory* factory = new LocalClassFactory();
    DWORD regCookie = 0;
    hr = CoRegisterClassObject(CLSID_LocalDaServer, factory, CLSCTX_LOCAL_SERVER,
                               REGCLS_MULTIPLEUSE, &regCookie);
    if(FAILED(hr)) {
        g_running = false;
        gw::logError("LocalDaServer: CoRegisterClassObject failed");
        pipeThread.join();
        hbThread.join();
        factory->Release();
        CoUninitialize();
        return 1;
    }
    gw::logInfo("LocalDaServer started (CLSID " + std::string(kClsidStr) + ")");
    while(g_running) Sleep(200);
    CoRevokeClassObject(regCookie);
    factory->Release();
    pipeThread.join();
    hbThread.join();
    {
        std::lock_guard<std::mutex> lk(g_tagsMtx);
        for(std::map<std::wstring, Tag*>::iterator it = g_tags.begin(); it != g_tags.end(); ++it)
            delete it->second;
        g_tags.clear();
    }
    {
        std::vector<Group*> gs;
        std::lock_guard<std::mutex> lk(g_groupsMtx);
        for(std::map<OPCHANDLE, Group*>::iterator it = g_groups.begin(); it != g_groups.end(); ++it)
            gs.push_back(it->second);
        g_groups.clear();
        for(size_t i = 0; i < gs.size(); i++) gs[i]->Release();
    }
    CoUninitialize();
    gw::logInfo("LocalDaServer stopped");
    return 0;
}
