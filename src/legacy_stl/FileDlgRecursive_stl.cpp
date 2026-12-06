#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define FDR_BUILD_DLL
#include <windows.h>
#include <shobjidl.h>
#include <commctrl.h>
#include <wrl/client.h>
#include <filesystem>
#include <vector>
#include <set>
#include <string>
#include <new>
#include <atomic>
#include <thread>
#include <stdio.h>
#include <wchar.h>
#include "FileDlgRecursive.h"

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

struct FDR_Result {
    std::vector<std::wstring> paths;   // 创建后只读 -> 并发读取安全
    std::atomic<long>         refs{1};
};

namespace {

constexpr UINT_PTR kSubclassId = 0x46445201;   // FDR\1

class DlgEvents : public IFileDialogEvents {
    LONG m_ref = 1;
    HWND m_hooked = nullptr;
public:
    IFileOpenDialog*      m_dlg = nullptr;     // 非拥有指针
    bool                  m_intercepted = false;
    std::vector<fs::path> m_picked;

    // IUnknown
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IFileDialogEvents) {
            *ppv = static_cast<IFileDialogEvents*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    IFACEMETHODIMP_(ULONG) Release() override {
        ULONG r = InterlockedDecrement(&m_ref);
        if (!r) delete this;
        return r;
    }

    // IFileDialogEvents
    IFACEMETHODIMP OnFolderChange(IFileDialog* d) override { Hook(d); return S_OK; }
    IFACEMETHODIMP OnSelectionChange(IFileDialog* d) override { Hook(d); return S_OK; }
    IFACEMETHODIMP OnFileOk(IFileDialog*) override { return S_OK; }
    IFACEMETHODIMP OnFolderChanging(IFileDialog*, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP OnShareViolation(IFileDialog*, IShellItem*, FDE_SHAREVIOLATION_RESPONSE*) override { return S_OK; }
    IFACEMETHODIMP OnTypeChange(IFileDialog*) override { return S_OK; }
    IFACEMETHODIMP OnOverwrite(IFileDialog*, IShellItem*, FDE_OVERWRITE_RESPONSE*) override { return S_OK; }

    void Hook(IFileDialog* d) {
        if (m_hooked) return;
        ComPtr<IOleWindow> ow;
        HWND h = nullptr;
        if (SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&ow))) &&
            SUCCEEDED(ow->GetWindow(&h)) && h) {
            if (SetWindowSubclass(h, SubProc, kSubclassId, reinterpret_cast<DWORD_PTR>(this)))
                m_hooked = h;
        }
    }

    // 对话框关闭后、本对象销毁前调用，防止子类化回调持有悬空指针
    void Unhook() {
        if (m_hooked && IsWindow(m_hooked))
            RemoveWindowSubclass(m_hooked, SubProc, kSubclassId);
        m_hooked = nullptr;
    }

    static LRESULT CALLBACK SubProc(HWND h, UINT msg, WPARAM wp, LPARAM lp,
                                    UINT_PTR id, DWORD_PTR ref) {
        auto* self = reinterpret_cast<DlgEvents*>(ref);
        if (msg == WM_COMMAND && LOWORD(wp) == IDOK) {
            OutputDebugStringW(L"[FDR] IDOK received\n");
            if (self->OnOpenClicked()) return 0;
        } else if (msg == WM_NCDESTROY) {
            self->m_hooked = nullptr;
            RemoveWindowSubclass(h, SubProc, id);
        }
        return DefSubclassProc(h, msg, wp, lp);
    }

    bool OnOpenClicked() {
        if (!m_dlg) return false;
        ComPtr<IShellItemArray> arr;
        if (FAILED(m_dlg->GetSelectedItems(&arr)) || !arr) return false;

        DWORD n = 0;
        arr->GetCount(&n);
        std::vector<fs::path> paths;
        bool hasDir = false;
        for (DWORD i = 0; i < n; ++i) {
            ComPtr<IShellItem> it;
            if (FAILED(arr->GetItemAt(i, &it))) continue;
            PWSTR s = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &s)) && s) {
                fs::path p(s);
                CoTaskMemFree(s);
                std::error_code ec;
                if (fs::is_directory(p, ec)) hasDir = true;
                paths.push_back(std::move(p));
            }
        }
        if (!hasDir) return false;

        m_picked = std::move(paths);
        m_intercepted = true;

        HRESULT chr = m_dlg->Close(S_OK);
        wchar_t buf[128];
        swprintf_s(buf, L"[FDR] intercepted %u item(s), Close hr=0x%08X\n",
                   (unsigned)m_picked.size(), (unsigned)chr);
        OutputDebugStringW(buf);

        // Close() 在对话框处理 IDOK 期间可能不生效，再投递一条 IDCANCEL 保证关闭。
        // 已置 m_intercepted，PickImpl 会把“取消”视为成功。
        if (m_hooked)
            PostMessageW(m_hooked, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        return true;
    }
};

void ExpandInto(const std::vector<fs::path>& in, bool expand, std::vector<std::wstring>& out) {
    std::set<std::wstring> seen;
    auto add = [&](const fs::path& p) {
        std::wstring w = p.wstring();
        if (seen.insert(w).second) out.push_back(std::move(w));
    };
    for (auto& p : in) {
        std::error_code ec;
        if (expand && fs::is_directory(p, ec)) {
            ec.clear();
            fs::recursive_directory_iterator it(
                p, fs::directory_options::skip_permission_denied, ec), end;
            for (; it != end; it.increment(ec)) {
                if (ec) { ec.clear(); continue; }
                std::error_code e2;
                if (it->is_regular_file(e2)) add(it->path());
            }
        } else {
            add(p);
        }
    }
}

HRESULT PickImpl(HWND owner, const FDR_Options* opt, FDR_Result** out) {
    ComPtr<IFileOpenDialog> dlg;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dlg));
    if (FAILED(hr)) return hr;

    DWORD o = 0;
    dlg->GetOptions(&o);
    dlg->SetOptions(o | FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);

    unsigned flags = 0;
    if (opt) {
        flags = opt->flags;
        if (opt->title && *opt->title) dlg->SetTitle(opt->title);
        if (opt->initialDir && *opt->initialDir) {
            ComPtr<IShellItem> folder;
            if (SUCCEEDED(SHCreateItemFromParsingName(opt->initialDir, nullptr,
                                                      IID_PPV_ARGS(&folder))))
                dlg->SetFolder(folder.Get());
        }
    }
    const bool expand = !(flags & FDR_FLAG_NO_EXPAND);

    auto* ev = new (std::nothrow) DlgEvents();
    if (!ev) return E_OUTOFMEMORY;
    ev->m_dlg = dlg.Get();
    DWORD cookie = 0;
    dlg->Advise(ev, &cookie);

    hr = dlg->Show(owner);            // 模态
    if (ev->m_intercepted) hr = S_OK; // 我们主动关闭的，不是用户取消
    ev->Unhook();
    dlg->Unadvise(cookie);

    if (SUCCEEDED(hr)) {
        std::vector<fs::path> picked;
        if (ev->m_intercepted) {
            picked = std::move(ev->m_picked);
        } else {
            ComPtr<IShellItemArray> arr;
            if (SUCCEEDED(dlg->GetResults(&arr)) && arr) {
                DWORD n = 0;
                arr->GetCount(&n);
                for (DWORD i = 0; i < n; ++i) {
                    ComPtr<IShellItem> it;
                    PWSTR s = nullptr;
                    if (SUCCEEDED(arr->GetItemAt(i, &it)) &&
                        SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &s)) && s) {
                        picked.emplace_back(s);
                        CoTaskMemFree(s);
                    }
                }
            }
        }
        auto* r = new (std::nothrow) FDR_Result();
        if (!r) { ev->Release(); return E_OUTOFMEMORY; }
        ExpandInto(picked, expand, r->paths);   // 对话框已关闭，不阻塞其 UI
        *out = r;
        hr = S_OK;
    }
    ev->Release();
    return hr;
}

} // namespace

namespace {

HRESULT SafePick(HWND owner, const FDR_Options* opt, FDR_Result** out) {
    try {
        return PickImpl(owner, opt, out);
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_FAIL;
    }
}

// 调用线程是 MTA 时：在专用 STA 线程上运行对话框，调用线程等待。
// opt 指向的字符串由调用方持有，且调用方在 join 前不会返回，所以线程内可安全读取。
HRESULT PickOnDedicatedSta(HWND owner, const FDR_Options* opt, FDR_Result** out) {
    HRESULT hr = E_FAIL;
    try {
        std::thread t([&] {
            HRESULT hi = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            if (SUCCEEDED(hi)) {
                hr = SafePick(owner, opt, out);   // ComPtr 均在 PickImpl 内释放
                CoUninitialize();
            } else {
                hr = hi;
            }
        });
        t.join();
    } catch (...) {                               // std::system_error：线程创建失败
        return E_FAIL;
    }
    return hr;
}

} // namespace

extern "C" {

FDR_API HRESULT __cdecl FDR_PickFiles(HWND owner, const FDR_Options* opt, FDR_Result** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (opt && opt->cbSize < sizeof(FDR_Options)) return E_INVALIDARG;

    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (hrInit == RPC_E_CHANGED_MODE)             // 调用线程已是 MTA
        return PickOnDedicatedSta(owner, opt, out);
    if (FAILED(hrInit)) return hrInit;

    HRESULT hr = SafePick(owner, opt, out);       // S_OK / S_FALSE 都需要配对 Uninitialize
    CoUninitialize();
    return hr;
}

FDR_API HRESULT __cdecl FDR_ExpandPaths(const wchar_t* const* paths, size_t count,
                                        unsigned int flags, FDR_Result** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (count && !paths) return E_INVALIDARG;
    try {
        std::vector<fs::path> in;
        in.reserve(count);
        for (size_t i = 0; i < count; ++i)
            if (paths[i] && *paths[i]) in.emplace_back(paths[i]);

        auto* r = new (std::nothrow) FDR_Result();
        if (!r) return E_OUTOFMEMORY;
        try {
            ExpandInto(in, !(flags & FDR_FLAG_NO_EXPAND), r->paths);
        } catch (...) {
            delete r;
            throw;
        }
        *out = r;
        return S_OK;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_FAIL;
    }
}

FDR_API size_t __cdecl FDR_GetCount(const FDR_Result* r) {
    return r ? r->paths.size() : 0;
}

FDR_API const wchar_t* __cdecl FDR_GetPath(const FDR_Result* r, size_t index) {
    if (!r || index >= r->paths.size()) return nullptr;
    return r->paths[index].c_str();
}

FDR_API void __cdecl FDR_AddRef(FDR_Result* r) {
    if (r) r->refs.fetch_add(1, std::memory_order_relaxed);
}

FDR_API void __cdecl FDR_Free(FDR_Result* r) {
    if (r && r->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) delete r;
}

FDR_API unsigned int __cdecl FDR_GetVersion(void) { return (1u << 16) | 1u; }

} // extern "C"

BOOL APIENTRY DllMain(HMODULE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(h);
    return TRUE;
}
