// 演示：隐式链接 FileDlgRecursive.dll
// 输出不依赖 wprintf/locale/代码页：控制台用 WriteConsoleW，重定向时输出 UTF-8。
#include <windows.h>
#include <string>
#include "FileDlgRecursive.h"

static void Print(const std::wstring& s) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0, written = 0;
    if (GetConsoleMode(h, &mode)) {                       // 真·控制台
        WriteConsoleW(h, s.c_str(), (DWORD)s.size(), &written, nullptr);
    } else {                                              // 重定向到文件/管道
        int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(),
                                    nullptr, 0, nullptr, nullptr);
        std::string u(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(),
                            &u[0], n, nullptr, nullptr);
        WriteFile(h, u.data(), (DWORD)u.size(), &written, nullptr);
    }
}

int wmain() {
    FDR_Options opt = {};
    opt.cbSize = sizeof(opt);
    opt.title  = L"选择文件或文件夹";
    opt.flags  = 0;                       // FDR_FLAG_NO_EXPAND 可关闭展开

    FDR_Result* r = nullptr;
    HRESULT hr = FDR_PickFiles(nullptr, &opt, &r);
    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) { Print(L"已取消\r\n"); return 0; }
    if (FAILED(hr)) {
        Print(L"失败: 0x" + std::to_wstring((unsigned)hr) + L"\r\n");
        return 1;
    }

    size_t n = FDR_GetCount(r);
    Print(L"共 " + std::to_wstring(n) + L" 个文件\r\n");
    for (size_t i = 0; i < n; ++i)
        Print(std::wstring(FDR_GetPath(r, i)) + L"\r\n");
    FDR_Free(r);
    return 0;
}
