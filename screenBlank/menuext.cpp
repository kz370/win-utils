// screenBlankMenu.dll - Explorer right-click menu for screenBlank.
//
// A classic shell context-menu handler (desktop and folder background). It exists so the
// entries can be grayed out: Explorer asks it every time the menu opens, and it checks the
// state screenBlank.exe publishes under HKCU\Software\screenBlank. The entries that would
// blank or turn off the last open screen come up disabled.
//
// Registered per user (no admin) by "screenBlank.exe install-menu". On Windows 11 the menu
// is under "Show more options" (or Shift+right-click).

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <new>
#include <string>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")

// Must match kMenuClsid in screenBlank.cpp.
static const GUID CLSID_ScreenBlankMenu = {
    0xB6D3A1F2, 0x5C7E, 0x4E3A, {0x9A, 0x41, 0x7D, 0x2F, 0x0C, 0x8E, 0x5B, 0x19}};

static const wchar_t kMainClass[] = L"screenBlank.Main";
static const wchar_t kStateKey[]  = L"Software\\screenBlank";

static LONG      g_refs;
static HINSTANCE g_dll;

enum Rule { R_ALWAYS, R_THIS_SCREEN, R_NEEDS_TWO };

struct Entry {
    const wchar_t* text;  // nullptr = separator
    const wchar_t* args;
    Rule rule;
};

// "Blank all screens" and "Dim / undim all screens" are deliberately not here: one screen has
// to stay open, so there is no menu entry that affects every screen.
static const Entry kEntries[] = {
    {L"Blank this screen", L"cursor", R_THIS_SCREEN},
    {L"Turn this screen off", L"off-cursor", R_THIS_SCREEN},
    {L"Blank all except this screen", L"others", R_NEEDS_TWO},
    {nullptr, nullptr, R_ALWAYS},
    {L"Turn all screens on", L"on-all", R_ALWAYS},
    {nullptr, nullptr, R_ALWAYS},
    {L"Screens...", L"screens", R_ALWAYS},
    {L"Settings...", L"settings", R_ALWAYS},
};

struct State {
    bool known = false;  // screenBlank is running and has published its screens
    DWORD connected = 0;
    std::vector<std::wstring> open;  // screens (\\.\DISPLAYn) showing the desktop untouched
};

static State ReadState() {
    State s;
    if (!FindWindowW(kMainClass, nullptr)) return s;  // not running: published state would be stale
    DWORD size = sizeof(s.connected);
    if (RegGetValueW(HKEY_CURRENT_USER, kStateKey, L"Connected", RRF_RT_REG_DWORD, nullptr, &s.connected, &size) !=
        ERROR_SUCCESS)
        return s;
    s.known = true;
    size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kStateKey, L"Open", RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &size) ==
            ERROR_SUCCESS &&
        size >= sizeof(wchar_t)) {
        std::vector<wchar_t> buf(size / sizeof(wchar_t) + 2, L'\0');
        if (RegGetValueW(HKEY_CURRENT_USER, kStateKey, L"Open", RRF_RT_REG_MULTI_SZ, nullptr, buf.data(), &size) ==
            ERROR_SUCCESS) {
            for (const wchar_t* p = buf.data(); *p; p += wcslen(p) + 1) s.open.emplace_back(p);
        }
    }
    return s;
}

// The screen the mouse is on, i.e. the one that was right-clicked.
static std::wstring CursorDevice() {
    POINT pt;
    GetCursorPos(&pt);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi)) return L"";
    return mi.szDevice;
}

static bool Disabled(Rule rule, const State& st, const std::wstring& thisDevice) {
    if (!st.known) return false;
    switch (rule) {
    case R_THIS_SCREEN:
        // The last open screen can't be blanked or turned off.
        return st.open.size() == 1 && _wcsicmp(st.open[0].c_str(), thisDevice.c_str()) == 0;
    case R_NEEDS_TWO:
        return st.connected < 2;
    default:
        return false;
    }
}

static std::wstring ExePath() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(g_dll, buf, ARRAYSIZE(buf));
    std::wstring p(buf, n);
    size_t slash = p.find_last_of(L"\\/");
    return (slash == std::wstring::npos ? std::wstring(L".") : p.substr(0, slash)) + L"\\screenBlank.exe";
}

// ---------------------------------------------------------------------------
// COM
// ---------------------------------------------------------------------------

class MenuExt : public IShellExtInit, public IContextMenu {
public:
    MenuExt() : m_ref(1) { InterlockedIncrement(&g_refs); }
    ~MenuExt() { InterlockedDecrement(&g_refs); }

    // IUnknown
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IShellExtInit) *ppv = static_cast<IShellExtInit*>(this);
        else if (riid == IID_IContextMenu) *ppv = static_cast<IContextMenu*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = static_cast<ULONG>(InterlockedDecrement(&m_ref));
        if (!r) delete this;
        return r;
    }

    // IShellExtInit: nothing to remember, the menu only depends on the mouse position.
    STDMETHODIMP Initialize(PCIDLIST_ABSOLUTE, IDataObject*, HKEY) override { return S_OK; }

    // IContextMenu
    STDMETHODIMP QueryContextMenu(HMENU menu, UINT index, UINT idFirst, UINT idLast, UINT flags) override {
        if (flags & CMF_DEFAULTONLY) return MAKE_HRESULT(SEVERITY_SUCCESS, FACILITY_NULL, 0);
        const UINT count = ARRAYSIZE(kEntries);
        if (idFirst + count - 1 > idLast) return MAKE_HRESULT(SEVERITY_SUCCESS, FACILITY_NULL, 0);

        const State st = ReadState();
        const std::wstring dev = CursorDevice();
        HMENU sub = CreatePopupMenu();
        if (!sub) return E_OUTOFMEMORY;
        for (UINT i = 0; i < count; ++i) {
            const Entry& e = kEntries[i];
            if (!e.text) {
                AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
                continue;
            }
            UINT f = MF_STRING | (Disabled(e.rule, st, dev) ? (MF_GRAYED | MF_DISABLED) : 0);
            AppendMenuW(sub, f, idFirst + i, e.text);
        }
        if (!InsertMenuW(menu, index, MF_BYPOSITION | MF_POPUP | MF_STRING, reinterpret_cast<UINT_PTR>(sub),
                         L"screenBlank")) {
            DestroyMenu(sub);
            return E_FAIL;
        }
        return MAKE_HRESULT(SEVERITY_SUCCESS, FACILITY_NULL, count);
    }

    STDMETHODIMP InvokeCommand(CMINVOKECOMMANDINFO* ici) override {
        if (!ici || HIWORD(reinterpret_cast<ULONG_PTR>(ici->lpVerb)) != 0) return E_INVALIDARG;
        const UINT id = LOWORD(reinterpret_cast<ULONG_PTR>(ici->lpVerb));
        if (id >= ARRAYSIZE(kEntries) || !kEntries[id].text) return E_INVALIDARG;
        // Check again: the state may have changed while the menu was open.
        const State st = ReadState();
        if (Disabled(kEntries[id].rule, st, CursorDevice())) return S_OK;
        const std::wstring exe = ExePath();
        std::wstring dir = exe.substr(0, exe.find_last_of(L"\\/"));
        ShellExecuteW(nullptr, L"open", exe.c_str(), kEntries[id].args, dir.c_str(), SW_HIDE);
        return S_OK;
    }

    STDMETHODIMP GetCommandString(UINT_PTR, UINT, UINT*, CHAR*, UINT) override { return E_NOTIMPL; }

private:
    LONG m_ref;
};

class Factory : public IClassFactory {
public:
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }   // static object
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        MenuExt* p = new (std::nothrow) MenuExt;
        if (!p) return E_OUTOFMEMORY;
        HRESULT hr = p->QueryInterface(riid, ppv);
        p->Release();
        return hr;
    }
    STDMETHODIMP LockServer(BOOL lock) override {
        if (lock) InterlockedIncrement(&g_refs); else InterlockedDecrement(&g_refs);
        return S_OK;
    }
};

static Factory g_factory;

#pragma comment(linker, "/EXPORT:DllGetClassObject,PRIVATE")
#pragma comment(linker, "/EXPORT:DllCanUnloadNow,PRIVATE")

extern "C" BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_dll = inst;
        DisableThreadLibraryCalls(inst);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (!IsEqualCLSID(clsid, CLSID_ScreenBlankMenu)) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(riid, ppv);
}

STDAPI DllCanUnloadNow() {
    return g_refs == 0 ? S_OK : S_FALSE;
}
