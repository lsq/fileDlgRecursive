#pragma once
// FileDlgRecursive - 选择文件夹后点“打开”，返回文件夹下所有文件（递归）
// 纯 C 接口，C / C++ / C# (P/Invoke) / Python (ctypes) 均可调用。
#include <windows.h>
#include <stddef.h>

#ifdef FDR_BUILD_DLL
#  define FDR_API __declspec(dllexport)
#else
#  define FDR_API __declspec(dllimport)
#endif

#ifdef __cplusplus
extern "C" {
#endif

// 选项标志
#define FDR_FLAG_NO_EXPAND  0x00000001  // 不展开文件夹：原样返回所选路径（文件夹也在其中）

typedef struct FDR_Options {
    unsigned int   cbSize;      // 必须填 sizeof(FDR_Options)
    const wchar_t* title;       // 对话框标题，可为 NULL
    const wchar_t* initialDir;  // 初始目录，可为 NULL
    unsigned int   flags;       // FDR_FLAG_*
} FDR_Options;

typedef struct FDR_Result FDR_Result;   // 不透明句柄

// ---------------------------------------------------------------------------
// 线程安全约定
//  1. 所有函数可在任意线程并发调用，库内没有全局可变状态。
//  2. FDR_PickFiles 在“调用线程”上弹出独立的模态对话框：
//     - 调用线程为 STA（如 UI 线程）：直接在该线程运行；
//     - 调用线程为 MTA（如 .NET 线程池线程）：自动切到专用 STA 线程运行，
//       调用线程阻塞等待。此时 owner 建议传 NULL，或传属于有消息循环的 UI 线程的窗口。
//  3. FDR_Result 创建后内容只读，可被多个线程并发读取。
//     跨线程共享时：每个持有者各自 FDR_AddRef，用完各自 FDR_Free。
//     不能在没有持有引用的情况下读取（即：别人 Free 掉最后一个引用后再读是错误用法）。
// ---------------------------------------------------------------------------

// 弹出对话框（模态，必须在 UI 线程调用，内部会自行初始化 COM）。
//  owner : 父窗口，可为 NULL
//  opt   : 可为 NULL（使用默认值）
//  out   : 返回结果句柄，用完必须 FDR_Free
// 返回值：
//  S_OK                                   成功，out 非 NULL
//  HRESULT_FROM_WIN32(ERROR_CANCELLED)    用户取消，out 为 NULL
//  其他                                    失败，out 为 NULL
FDR_API HRESULT        __cdecl FDR_PickFiles(HWND owner, const FDR_Options* opt, FDR_Result** out);

FDR_API size_t         __cdecl FDR_GetCount(const FDR_Result* r);
// 返回的指针在 FDR_Free 之前有效；index 越界返回 NULL
FDR_API const wchar_t* __cdecl FDR_GetPath(const FDR_Result* r, size_t index);
// 引用计数 +1（用于把结果交给其他线程）
FDR_API void           __cdecl FDR_AddRef(FDR_Result* r);
// 引用计数 -1，归零时释放。FDR_PickFiles 返回的结果初始引用计数为 1。
FDR_API void           __cdecl FDR_Free(FDR_Result* r);

// 不弹对话框，直接展开给定路径：文件原样保留，文件夹递归取所有文件，去重。
// 可在任意线程调用，适合配合 FDR_FLAG_NO_EXPAND 在工作线程里做耗时遍历。
FDR_API HRESULT        __cdecl FDR_ExpandPaths(const wchar_t* const* paths, size_t count,
                                               unsigned int flags, FDR_Result** out);

// 版本号：高 16 位主版本，低 16 位次版本
FDR_API unsigned int   __cdecl FDR_GetVersion(void);

#ifdef __cplusplus
}
#endif
