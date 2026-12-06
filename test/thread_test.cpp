// FileDlgRecursive 线程安全测试
//   FileDlgTest.exe               自动测试（无界面，可放进 CI）
//   FileDlgTest.exe --interactive 追加交互测试（会弹出对话框，需要人操作）
// 返回值：失败的断言数量（0 = 全部通过）
#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#include "FileDlgRecursive.h"

namespace fs = std::filesystem;

static std::atomic<int> g_fail{0};
#define CHECK(cond) do { if (!(cond)) { ++g_fail; \
    std::printf("  [FAIL] %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

// ---------- 输出（中文安全）----------
static void Print(const std::wstring& s) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0, w = 0;
    if (GetConsoleMode(h, &mode)) {
        WriteConsoleW(h, s.c_str(), (DWORD)s.size(), &w, nullptr);
    } else {
        int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
        std::string u(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &u[0], n, nullptr, nullptr);
        WriteFile(h, u.data(), (DWORD)u.size(), &w, nullptr);
    }
}

// ---------- 测试夹具 ----------
// root/dir0..dir4/{f0..f9.txt, sub/g0..g9.txt}  共 100 个文件
static const size_t kTreeFiles = 100;

static size_t MakeTree(const fs::path& root) {
    size_t n = 0;
    for (int d = 0; d < 5; ++d) {
        fs::path dir = root / (L"dir" + std::to_wstring(d));
        fs::create_directories(dir / L"sub");
        for (int f = 0; f < 10; ++f) {
            std::ofstream(dir / (L"f" + std::to_wstring(f) + L".txt")) << "x"; ++n;
            std::ofstream(dir / L"sub" / (L"g" + std::to_wstring(f) + L".txt")) << "y"; ++n;
        }
    }
    return n;
}

static HRESULT Expand(const std::vector<std::wstring>& in, unsigned flags, FDR_Result** r) {
    std::vector<const wchar_t*> p;
    for (auto& s : in) p.push_back(s.c_str());
    return FDR_ExpandPaths(p.data(), p.size(), flags, r);
}

// FNV-1a，对结果中所有路径求摘要（顺序相关）
static uint64_t HashResult(const FDR_Result* r) {
    uint64_t h = 1469598103934665603ull;
    size_t n = FDR_GetCount(r);
    for (size_t i = 0; i < n; ++i) {
        const wchar_t* s = FDR_GetPath(r, i);
        if (!s) { h ^= 0xDEAD; continue; }
        for (; *s; ++s) { h ^= (uint64_t)*s; h *= 1099511628211ull; }
    }
    return h;
}

// ===================== 自动测试 =====================

static void Test_InvalidArgs() {
    std::puts("[1] invalid arguments");
    CHECK(FDR_PickFiles(nullptr, nullptr, nullptr) == E_POINTER);
    FDR_Options bad = {}; bad.cbSize = 1;
    FDR_Result* r = reinterpret_cast<FDR_Result*>(1);
    CHECK(FDR_PickFiles(nullptr, &bad, &r) == E_INVALIDARG);
    CHECK(r == nullptr);                       // out 必须被清零
    CHECK(FDR_ExpandPaths(nullptr, 0, 0, nullptr) == E_POINTER);
    CHECK(FDR_ExpandPaths(nullptr, 3, 0, &r) == E_INVALIDARG);
    CHECK(FDR_GetCount(nullptr) == 0);
    CHECK(FDR_GetPath(nullptr, 0) == nullptr);
    FDR_Free(nullptr);                         // 不崩溃
    FDR_AddRef(nullptr);

    FDR_Result* e = nullptr;                   // 空输入 -> 空结果
    CHECK(FDR_ExpandPaths(nullptr, 0, 0, &e) == S_OK && e);
    CHECK(FDR_GetCount(e) == 0);
    CHECK(FDR_GetPath(e, 0) == nullptr);       // 越界
    FDR_Free(e);
}

static void Test_ExpandSemantics(const fs::path& root) {
    std::puts("[2] expand semantics (files + folders, dedupe, NO_EXPAND)");
    std::ofstream(root / L"solo.txt") << "z";

    std::vector<std::wstring> in = {
        (root / L"dir0").wstring(),                      // 文件夹 -> 20 个文件
        (root / L"solo.txt").wstring(),                  // 文件   -> 1
        (root / L"dir0" / L"f0.txt").wstring(),          // 与文件夹内重复 -> 去重
        (root / L"dir0").wstring(),                      // 重复文件夹 -> 去重
    };
    FDR_Result* r = nullptr;
    CHECK(Expand(in, 0, &r) == S_OK && r);
    CHECK(FDR_GetCount(r) == 21);
    FDR_Free(r);

    r = nullptr;
    CHECK(Expand(in, FDR_FLAG_NO_EXPAND, &r) == S_OK && r);
    CHECK(FDR_GetCount(r) == 3);                         // 原样返回（去重后）
    FDR_Free(r);

    fs::remove(root / L"solo.txt");
}

static void Test_ConcurrentExpand(const fs::path& root) {
    std::puts("[3] concurrent FDR_ExpandPaths (16 threads x 20 iterations)");
    const std::wstring rootStr = root.wstring();
    FDR_Result* ref = nullptr;
    Expand({rootStr}, 0, &ref);
    CHECK(ref && FDR_GetCount(ref) == kTreeFiles);
    // 目录遍历顺序依赖文件系统，因此用“数量 + 排序后摘要”比较，而不是顺序摘要
    auto sortedHash = [](const FDR_Result* r) {
        std::vector<std::wstring> v;
        for (size_t i = 0; i < FDR_GetCount(r); ++i) v.emplace_back(FDR_GetPath(r, i));
        std::sort(v.begin(), v.end());
        uint64_t h = 1469598103934665603ull;
        for (auto& s : v) for (wchar_t c : s) { h ^= (uint64_t)c; h *= 1099511628211ull; }
        return h;
    };
    const uint64_t refHash = sortedHash(ref);
    FDR_Free(ref);

    std::vector<std::thread> ts;
    for (int t = 0; t < 16; ++t)
        ts.emplace_back([&] {
            for (int i = 0; i < 20; ++i) {
                FDR_Result* r = nullptr;
                CHECK(Expand({rootStr}, 0, &r) == S_OK && r);
                if (!r) continue;
                CHECK(FDR_GetCount(r) == kTreeFiles);
                CHECK(sortedHash(r) == refHash);
                FDR_Free(r);
            }
        });
    for (auto& t : ts) t.join();
}

static void Test_SharedResultRefcount(const fs::path& root) {
    std::puts("[4] shared result: AddRef/Free across threads, owner frees early");
    FDR_Result* r = nullptr;
    Expand({root.wstring()}, 0, &r);
    CHECK(r != nullptr);
    if (!r) return;
    const size_t n = FDR_GetCount(r);
    const uint64_t h = HashResult(r);

    std::vector<std::thread> ts;
    for (int t = 0; t < 8; ++t) {
        FDR_AddRef(r);                         // 在启动线程前，由持有者加引用
        ts.emplace_back([r, n, h] {
            for (int i = 0; i < 50; ++i) {
                CHECK(FDR_GetCount(r) == n);
                CHECK(HashResult(r) == h);     // 并发读取，内容恒定
            }
            FDR_Free(r);                       // 释放自己的引用
        });
    }
    FDR_Free(r);   // 创建者的引用在读线程运行期间就释放；对象靠其他引用存活
    for (auto& t : ts) t.join();               // 最后一个线程 Free 时真正销毁（配合 ASan 可发现 UAF/泄漏）
}

static void Test_ConcurrentPickInvalid() {
    std::puts("[5] concurrent FDR_PickFiles argument validation (no UI)");
    std::vector<std::thread> ts;
    for (int t = 0; t < 8; ++t)
        ts.emplace_back([t] {
            if (t % 2) CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            else       CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            for (int i = 0; i < 100; ++i) {
                FDR_Options bad = {}; bad.cbSize = 1;
                FDR_Result* r = nullptr;
                CHECK(FDR_PickFiles(nullptr, &bad, &r) == E_INVALIDARG);
            }
            CoUninitialize();
        });
    for (auto& t : ts) t.join();
}

// ===================== 交互测试 =====================

static void ShowResult(const wchar_t* tag, HRESULT hr, FDR_Result* r) {
    std::wstring s = std::wstring(L"[") + tag + L"] hr=0x";
    wchar_t buf[16]; swprintf_s(buf, L"%08X", (unsigned)hr);
    s += buf;
    if (r) s += L"  files=" + std::to_wstring(FDR_GetCount(r));
    Print(s + L"\r\n");
}

static void Interactive_Sta() {
    Print(L"[I1] STA 线程调用：选择文件夹或文件，点“打开”\r\n");
    std::thread t([] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        FDR_Options o = {}; o.cbSize = sizeof(o); o.title = L"I1 - STA 线程";
        FDR_Result* r = nullptr;
        HRESULT hr = FDR_PickFiles(nullptr, &o, &r);
        ShowResult(L"I1", hr, r);
        FDR_Free(r);
        CoUninitialize();
    });
    t.join();
}

static void Interactive_Mta() {
    Print(L"[I2] MTA 线程调用（自动切换到专用 STA 线程）：应能正常弹出并返回\r\n");
    std::thread t([] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        FDR_Options o = {}; o.cbSize = sizeof(o); o.title = L"I2 - MTA 线程";
        FDR_Result* r = nullptr;
        HRESULT hr = FDR_PickFiles(nullptr, &o, &r);
        ShowResult(L"I2", hr, r);
        CHECK(hr == S_OK || hr == HRESULT_FROM_WIN32(ERROR_CANCELLED));
        FDR_Free(r);
        CoUninitialize();
    });
    t.join();
}

static void Interactive_TwoDialogs() {
    Print(L"[I3] 两个线程同时各弹一个对话框：互不影响，各自返回\r\n");
    auto worker = [](const wchar_t* title, bool mta) {
        CoInitializeEx(nullptr, mta ? COINIT_MULTITHREADED : COINIT_APARTMENTTHREADED);
        FDR_Options o = {}; o.cbSize = sizeof(o); o.title = title;
        FDR_Result* r = nullptr;
        HRESULT hr = FDR_PickFiles(nullptr, &o, &r);
        ShowResult(title, hr, r);
        FDR_Free(r);
        CoUninitialize();
    };
    std::thread a(worker, L"I3-A (STA)", false);
    std::thread b(worker, L"I3-B (MTA)", true);
    a.join(); b.join();
}

// ===================== main =====================

int wmain(int argc, wchar_t** argv) {
    bool interactive = false;
    for (int i = 1; i < argc; ++i)
        if (!wcscmp(argv[i], L"--interactive")) interactive = true;

    fs::path root = fs::temp_directory_path() /
                    (L"fdr_test_" + std::to_wstring(GetCurrentProcessId()));
    fs::remove_all(root);
    size_t made = MakeTree(root);
    CHECK(made == kTreeFiles);

    std::printf("FileDlgRecursive version 0x%08X\n", FDR_GetVersion());
    Test_InvalidArgs();
    Test_ExpandSemantics(root);
    Test_ConcurrentExpand(root);
    Test_SharedResultRefcount(root);
    Test_ConcurrentPickInvalid();

    if (interactive) {
        Interactive_Sta();
        Interactive_Mta();
        Interactive_TwoDialogs();
    }

    std::error_code ec;
    fs::remove_all(root, ec);

    if (g_fail == 0) std::puts("\nALL PASSED");
    else             std::printf("\n%d CHECK(S) FAILED\n", g_fail.load());
    return g_fail.load();
}
