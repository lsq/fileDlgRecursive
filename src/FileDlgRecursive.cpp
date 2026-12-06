// FileDlgRecursive —— “C 风格的 C++”实现
//   1. 不用异常和 RTTI   : 编译选项 /EHs-c- /GR- /D_HAS_EXCEPTIONS=0；所有失败用返回值传递
//   2. 不用 STL          : 容器见 fdr_containers.h（Vec / PathList），内存走 HeapAlloc
//   3. 遍历用 Win32 API  : FindFirstFileExW + 显式栈（无递归），长路径自动加 \\?\ 前缀，不进入目录重解析点
//   4. 导出接口保持 C    : 见 FileDlgRecursive.h，与 STL 版完全一致
//   5. 保留 RAII         : 自写 ComPtr / CoStr / FindHandle，作用域退出自动释放
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define FDR_BUILD_DLL
#include <windows.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <commctrl.h>
#include <process.h>
#include <new>            // 仅用 placement new（头文件内联，不引入运行库依赖）
#include <string.h>
#include <wchar.h>
#include "FileDlgRecursive.h"
#include "fdr_containers.h"

// ===================================================================
//  RAII 小工具（替代 WRL::ComPtr 等）
// ===================================================================
namespace fdr {

template <class T>
class ComPtr {
    T* p_ = nullptr;
public:
    ComPtr() {}
    ~ComPtr() { Reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    void Reset() { if (p_) { p_->Release(); p_ = nullptr; } }
    T**  Put()   { Reset(); return &p_; }          // 用于 IID_PPV_ARGS(x.Put()) 和输出参数
    T*   Get() const { return p_; }
    T*   operator->() const { return p_; }
    bool operator!() const { return p_ == nullptr; }
    explicit operator bool() const noexcept { return p_ != nullptr; } // 将 m_ptr 替换为你实际的指针成员名
};

struct CoStr {                                     // CoTaskMemFree 管理的字符串
    PWSTR p = nullptr;
    CoStr() {}
    ~CoStr() { if (p) CoTaskMemFree(p); }
    CoStr(const CoStr&) = delete;
    CoStr& operator=(const CoStr&) = delete;
    PWSTR* Put() { return &p; }
};

struct FindHandle {
    HANDLE h;
    explicit FindHandle(HANDLE x) : h(x) {}
    ~FindHandle() { if (h != INVALID_HANDLE_VALUE) FindClose(h); }
    FindHandle(const FindHandle&) = delete;
    FindHandle& operator=(const FindHandle&) = delete;
};

} // namespace fdr

// ===================================================================
//  结果对象：创建后只读，原子引用计数
// ===================================================================
struct FDR_Result {
    LONG          refs = 1;
    fdr::PathList list;
};

namespace fdr {

static FDR_Result* NewResult() {
    void* m = Mem::Alloc(sizeof(FDR_Result));
    return m ? new (m) FDR_Result() : nullptr;
}
static void DestroyResult(FDR_Result* r) {
    r->~FDR_Result();
    Mem::Free(r);
}

// ===================================================================
//  遍历（FindFirstFileExW + 显式栈）
// ===================================================================
static bool IsDirectory(const wchar_t* p, size_t len) {
    Vec<wchar_t> api;
    if (!AppendApiPath(api, p, len) || !api.Push(0)) return false;
    DWORD a = GetFileAttributesW(api.p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

// 入栈：s 含结尾 NUL，lenInclNul 为含 NUL 的长度
static bool PushDir(Vec<wchar_t>& pool, Vec<size_t>& offs, const wchar_t* s, size_t lenInclNul) {
    if (!offs.Reserve(offs.n + 1)) return false;
    const size_t start = pool.n;
    if (!pool.Append(s, lenInclNul)) return false;
    offs.Push(start);
    return true;
}

static inline bool IsDotName(const wchar_t* n) {
    return n[0] == L'.' && (n[1] == 0 || (n[1] == L'.' && n[2] == 0));
}

static HRESULT WalkDir(const wchar_t* root, size_t rootLen, PathList& out) {
    Vec<wchar_t> stackPool;  Vec<size_t> stackOffs;
    Vec<wchar_t> cur, pattern, child;

    if (!PushDir(stackPool, stackOffs, root, rootLen + 1)) return E_OUTOFMEMORY;

    while (stackOffs.n) {
        // 弹出一个目录到 cur（含结尾 NUL）
        const size_t start = stackOffs.p[--stackOffs.n];
        cur.n = 0;
        if (!cur.Append(stackPool.p + start, stackPool.n - start)) return E_OUTOFMEMORY;
        stackPool.n = start;
        const size_t curLen = cur.n - 1;
        const bool   needSep = curLen == 0 || cur.p[curLen - 1] != L'\\';

        // 搜索模式： <dir>\*
        pattern.n = 0;
        if (!AppendApiPath(pattern, cur.p, curLen)) return E_OUTOFMEMORY;
        if (needSep && !pattern.Push(L'\\')) return E_OUTOFMEMORY;
        if (!pattern.Push(L'*') || !pattern.Push(0)) return E_OUTOFMEMORY;

        WIN32_FIND_DATAW fd;
        FindHandle fh(FindFirstFileExW(pattern.p, FindExInfoBasic, &fd, FindExSearchNameMatch,
                                       nullptr, FIND_FIRST_EX_LARGE_FETCH));
        if (fh.h == INVALID_HANDLE_VALUE) continue;      // 无权限/已消失：跳过

        do {
            if (IsDotName(fd.cFileName)) continue;

            child.n = 0;
            if (!child.Append(cur.p, curLen)) return E_OUTOFMEMORY;
            if (needSep && !child.Push(L'\\')) return E_OUTOFMEMORY;
            if (!AppendZ(child, fd.cFileName) || !child.Push(0)) return E_OUTOFMEMORY;

            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                // 不跟随符号链接/junction，避免循环和越界
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                    if (!PushDir(stackPool, stackOffs, child.p, child.n)) return E_OUTOFMEMORY;
            } else {
                if (out.Add(child.p, child.n - 1) == PathList::kOom) return E_OUTOFMEMORY;
            }
        } while (FindNextFileW(fh.h, &fd));
    }
    return S_OK;
}

// 文件原样保留，文件夹展开为其下所有文件，结果去重
static HRESULT ExpandList(const PathList& in, bool expand, PathList& out) {
    for (size_t i = 0; i < in.Count(); ++i) {
        const wchar_t* p = in.At(i);
        const size_t len = wcslen(p);
        if (expand && IsDirectory(p, len)) {
            HRESULT hr = WalkDir(p, len, out);
            if (FAILED(hr)) return hr;
        } else if (out.Add(p, len) == PathList::kOom) {
            return E_OUTOFMEMORY;
        }
    }
    return S_OK;
}

// ===================================================================
//  读取对话框当前选择
//  GetSelectedItems 在文件+文件夹混选时可能只给出焦点项，所以同时读取
//  视图控件本身的选择（IFolderView2::GetSelection），再合并去重。
// ===================================================================
// 取得对话框内文件列表视图的全部选中项。失败时 out 为空。
static void GetViewSelection(IFileOpenDialog* dlg, ComPtr<IShellItemArray>& out) {
    // SID_STopLevelBrowser = {4C96BE40-915C-11CF-99D3-00AA004AE837}
    static const GUID kSidTopLevelBrowser =
        { 0x4C96BE40, 0x915C, 0x11CF, { 0x99, 0xD3, 0x00, 0xAA, 0x00, 0x4A, 0xE8, 0x37 } };

    ComPtr<IServiceProvider> sp;
    if (FAILED(dlg->QueryInterface(IID_PPV_ARGS(sp.Put())))) return;
    ComPtr<IShellBrowser> sb;
    if (FAILED(sp->QueryService(kSidTopLevelBrowser, IID_PPV_ARGS(sb.Put())))) return;
    ComPtr<IShellView> sv;
    if (FAILED(sb->QueryActiveShellView(sv.Put()))) return;
    ComPtr<IFolderView2> fv;
    if (FAILED(sv->QueryInterface(IID_PPV_ARGS(fv.Put())))) return;
    fv->GetSelection(FALSE, out.Put());
}

// 把数组里的文件系统路径加入 paths（自动去重）。返回 false 表示内存不足。
static bool AddItems(IShellItemArray* arr, PathList& paths, bool& hasDir, unsigned& seen) {
    seen = 0;
    DWORD n = 0;
    if (!arr || FAILED(arr->GetCount(&n))) return true;
    for (DWORD i = 0; i < n; ++i) {
        ComPtr<IShellItem> it;
        if (FAILED(arr->GetItemAt(i, it.Put()))) continue;
        CoStr s;
        if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, s.Put())) && s.p) {
            ++seen;
            const size_t len = wcslen(s.p);
            if (IsDirectory(s.p, len)) hasDir = true;
            if (paths.Add(s.p, len) == PathList::kOom) return false;
        }
    }
    return true;
}

// ===================================================================
//  对话框事件 + 子类化（逻辑与已验证的版本一致）
// ===================================================================
static const UINT_PTR kSubclassId = 0x46445201;   // FDR\1

class DlgEvents : public IFileDialogEvents {
    LONG m_ref = 1;
    HWND m_hooked = nullptr;
public:
    IFileOpenDialog* m_dlg = nullptr;     // 非拥有指针
    bool             m_intercepted = false;
    PathList         m_picked;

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
        if (!r) { this->~DlgEvents(); Mem::Free(this); }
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
        if (SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(ow.Put()))) &&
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
        DlgEvents* self = reinterpret_cast<DlgEvents*>(ref);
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

        ComPtr<IShellItemArray> viewSel, dlgSel;
        GetViewSelection(m_dlg, viewSel);          // 视图里高亮的全部项
        m_dlg->GetSelectedItems(dlgSel.Put());     // 对话框报告的选择（作为补充）

        PathList paths;
        bool hasDir = false;
        unsigned nView = 0, nDlg = 0;
        if (!AddItems(viewSel.Get(), paths, hasDir, nView)) return false;
        if (!AddItems(dlgSel.Get(), paths, hasDir, nDlg)) return false;

        wchar_t lg[128];
        wsprintfW(lg, L"[FDR] selection: view=%u dialog=%u merged=%u hasDir=%d\n",
                  nView, nDlg, (unsigned)paths.Count(), hasDir ? 1 : 0);
        OutputDebugStringW(lg);

        if (!hasDir) return false;                 // 纯文件：走系统默认流程

        m_picked.Swap(paths);
        m_intercepted = true;

        HRESULT chr = m_dlg->Close(S_OK);
        wchar_t buf[128];
        wsprintfW(buf, L"[FDR] intercepted %u item(s), Close hr=0x%08X\n",
                  (unsigned)m_picked.Count(), (unsigned)chr);
        OutputDebugStringW(buf);

        // Close() 在对话框处理 IDOK 期间可能不生效，再投递一条 IDCANCEL 保证关闭。
        // 已置 m_intercepted，PickImpl 会把“取消”视为成功。
        if (m_hooked)
            PostMessageW(m_hooked, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        return true;
    }
};

static DlgEvents* NewEvents() {
    void* m = Mem::Alloc(sizeof(DlgEvents));
    return m ? new (m) DlgEvents() : nullptr;
}

// ===================================================================
//  弹出对话框
// ===================================================================
static HRESULT PickImpl(HWND owner, const FDR_Options* opt, FDR_Result** out) {
    ComPtr<IFileOpenDialog> dlg;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(dlg.Put()));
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
                                                      IID_PPV_ARGS(folder.Put()))))
                dlg->SetFolder(folder.Get());
        }
    }
    const bool expand = !(flags & FDR_FLAG_NO_EXPAND);

    DlgEvents* ev = NewEvents();
    if (!ev) return E_OUTOFMEMORY;
    ev->m_dlg = dlg.Get();
    DWORD cookie = 0;
    dlg->Advise(ev, &cookie);

    hr = dlg->Show(owner);                 // 模态
    if (ev->m_intercepted) hr = S_OK;      // 我们主动关闭的，不是用户取消
    ev->Unhook();
    dlg->Unadvise(cookie);

    if (SUCCEEDED(hr)) {
        PathList direct;
        PathList* picked = &ev->m_picked;
        if (!ev->m_intercepted) {
            ComPtr<IShellItemArray> arr;
            if (SUCCEEDED(dlg->GetResults(arr.Put())) && arr) {
                DWORD n = 0;
                arr->GetCount(&n);
                for (DWORD i = 0; i < n; ++i) {
                    ComPtr<IShellItem> it;
                    CoStr s;
                    if (SUCCEEDED(arr->GetItemAt(i, it.Put())) &&
                        SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, s.Put())) && s.p) {
                        if (direct.Add(s.p, wcslen(s.p)) == PathList::kOom) {
                            ev->Release();
                            return E_OUTOFMEMORY;
                        }
                    }
                }
            }
            picked = &direct;
        }

        FDR_Result* r = NewResult();
        if (!r) { ev->Release(); return E_OUTOFMEMORY; }
        HRESULT eh = ExpandList(*picked, expand, r->list);   // 对话框已关闭，不阻塞其 UI
        if (FAILED(eh)) {
            DestroyResult(r);
            ev->Release();
            return eh;
        }
        *out = r;
        hr = S_OK;
    }
    ev->Release();
    return hr;
}

// 调用线程是 MTA 时：在专用 STA 线程上运行对话框，调用线程等待
struct StaJob {
    HWND               owner;
    const FDR_Options* opt;
    FDR_Result**       out;
    HRESULT            hr;
};

static unsigned __stdcall StaThreadProc(void* arg) {
    StaJob* j = static_cast<StaJob*>(arg);
    HRESULT hi = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (SUCCEEDED(hi)) {
        j->hr = PickImpl(j->owner, j->opt, j->out);   // 所有 COM 智能指针已在 PickImpl 内释放
        CoUninitialize();
    } else {
        j->hr = hi;
    }
    return 0;
}

static HRESULT PickOnDedicatedSta(HWND owner, const FDR_Options* opt, FDR_Result** out) {
    StaJob job = { owner, opt, out, E_FAIL };
    uintptr_t th = _beginthreadex(nullptr, 0, StaThreadProc, &job, 0, nullptr);
    if (!th) return E_FAIL;
    WaitForSingleObject(reinterpret_cast<HANDLE>(th), INFINITE);
    CloseHandle(reinterpret_cast<HANDLE>(th));
    return job.hr;
}

} // namespace fdr

// ===================================================================
//  导出的 C 接口
// ===================================================================
extern "C" {

FDR_API HRESULT __cdecl FDR_PickFiles(HWND owner, const FDR_Options* opt, FDR_Result** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (opt && opt->cbSize < sizeof(FDR_Options)) return E_INVALIDARG;

    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (hrInit == RPC_E_CHANGED_MODE)              // 调用线程已是 MTA
        return fdr::PickOnDedicatedSta(owner, opt, out);
    if (FAILED(hrInit)) return hrInit;

    HRESULT hr = fdr::PickImpl(owner, opt, out);   // S_OK / S_FALSE 都需要配对 Uninitialize
    CoUninitialize();
    return hr;
}

FDR_API HRESULT __cdecl FDR_ExpandPaths(const wchar_t* const* paths, size_t count,
                                        unsigned int flags, FDR_Result** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (count && !paths) return E_INVALIDARG;

    fdr::PathList in;
    for (size_t i = 0; i < count; ++i) {
        if (!paths[i] || !*paths[i]) continue;
        if (in.Add(paths[i], wcslen(paths[i])) == fdr::PathList::kOom) return E_OUTOFMEMORY;
    }

    FDR_Result* r = fdr::NewResult();
    if (!r) return E_OUTOFMEMORY;
    HRESULT hr = fdr::ExpandList(in, !(flags & FDR_FLAG_NO_EXPAND), r->list);
    if (FAILED(hr)) {
        fdr::DestroyResult(r);
        return hr;
    }
    *out = r;
    return S_OK;
}

FDR_API size_t __cdecl FDR_GetCount(const FDR_Result* r) {
    return r ? r->list.Count() : 0;
}

FDR_API const wchar_t* __cdecl FDR_GetPath(const FDR_Result* r, size_t index) {
    if (!r || index >= r->list.Count()) return nullptr;
    return r->list.At(index);
}

FDR_API void __cdecl FDR_AddRef(FDR_Result* r) {
    if (r) InterlockedIncrement(&r->refs);
}

FDR_API void __cdecl FDR_Free(FDR_Result* r) {
    if (r && InterlockedDecrement(&r->refs) == 0) fdr::DestroyResult(r);
}

FDR_API unsigned int __cdecl FDR_GetVersion(void) { return (1u << 16) | 2u; }

} // extern "C"

BOOL APIENTRY DllMain(HMODULE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(h);
    return TRUE;
}
