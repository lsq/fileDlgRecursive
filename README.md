# FileDlgRecursive (DLL)

系统文件打开对话框增强：选中文件夹点“打开”不进入，而是返回其下所有文件（递归）；
文件和文件夹混选时，返回文件 + 文件夹内所有文件（去重）。双击文件夹仍是系统原生的“进入”。

## 编译
- CMake:  `cmake --preset vs2022-x64` → `cmake --build --preset x64-release`
- 或在 VS 开发者命令行运行 `build.bat`
- 需要 VS2019/2022（C++17、std::filesystem）。x86/x64 DLL 需与调用进程位数一致。

## C 接口
见 include/FileDlgRecursive.h：FDR_PickFiles / FDR_GetCount / FDR_GetPath / FDR_Free。
返回 HRESULT_FROM_WIN32(ERROR_CANCELLED) 表示用户取消。

## C# 调用
```csharp
using System.Runtime.InteropServices;

static class Fdr {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct Options {
        public uint cbSize;
        public string title;
        public string initialDir;
        public uint flags;
    }
    [DllImport("FileDlgRecursive.dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern int FDR_PickFiles(IntPtr owner, ref Options opt, out IntPtr result);
    [DllImport("FileDlgRecursive.dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern UIntPtr FDR_GetCount(IntPtr r);
    [DllImport("FileDlgRecursive.dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern IntPtr FDR_GetPath(IntPtr r, UIntPtr index);
    [DllImport("FileDlgRecursive.dll", CallingConvention = CallingConvention.Cdecl)]
    public static extern void FDR_Free(IntPtr r);

    public static string[] Pick() {
        var o = new Options { cbSize = (uint)Marshal.SizeOf<Options>() };
        if (FDR_PickFiles(IntPtr.Zero, ref o, out var r) != 0) return Array.Empty<string>();
        try {
            int n = (int)FDR_GetCount(r);
            var a = new string[n];
            for (int i = 0; i < n; i++) a[i] = Marshal.PtrToStringUni(FDR_GetPath(r, (UIntPtr)i))!;
            return a;
        } finally { FDR_Free(r); }
    }
}
```
注意：C# 的调用线程必须是 STA（WinForms/WPF 主线程即可）。

## 实现风格：C 风格的 C++（v1.2）
| 措施 | 做法 |
|---|---|
| 不用异常和 RTTI | DLL 以 `/EHs-c- /GR- /D_HAS_EXCEPTIONS=0` 编译；所有失败用返回值传递 |
| 不用 STL | 自写 `Vec<T>` / `PathList`（src/fdr_containers.h），内存走 HeapAlloc |
| 遍历用 Win32 API | `FindFirstFileExW`（`FindExInfoBasic` + `LARGE_FETCH`）+ 显式栈，无递归；≥240 字符路径自动加 `\\?\` 前缀；不进入目录重解析点 |
| 导出接口保持 C | 头文件、函数签名与 v1.1 完全一致，调用方无需改动 |
| 保留 RAII | 自写 `ComPtr` / `CoStr` / `FindHandle`，作用域退出自动释放 |

行为差异（相对 STL 版）：结果顺序可能不同（显式栈为深度优先、同层逆序，本来也不保证顺序）；
去重为精确匹配（大小写不同视为不同路径）；不再跟随目录符号链接/junction。
`src/legacy_stl/` 是上一版 STL 实现，仅留作对照，不参与构建。

## 线程安全（v1.1）
- 库内无全局可变状态，所有函数可在任意线程并发调用。
- `FDR_PickFiles`：STA 线程直接运行；MTA 线程（如 .NET 线程池）自动切到专用 STA 线程，调用线程阻塞等待。
  owner 建议传 NULL，或传属于有消息循环的 UI 线程的窗口。
- `FDR_Result` 创建后只读，带原子引用计数。跨线程共享：持有者各自 `FDR_AddRef`，用完各自 `FDR_Free`。
- `FDR_ExpandPaths`：不弹窗，直接展开路径，可在工作线程里做耗时遍历（配合 `FDR_FLAG_NO_EXPAND`）。

## 测试
```
build.bat                  # 构建 DLL / demo / 测试
out\FileDlgTest.exe              # 自动测试（无界面，可进 CI）
out\FileDlgTest.exe --interactive  # 追加弹窗测试：STA、MTA、双对话框并发
build.bat asan             # AddressSanitizer 构建，建议再跑一遍测试
```
CMake：`ctest -C Release --test-dir build/x64`

## 注意
- 拦截依赖“打开”按钮 ID 为 IDOK（系统实现细节），请在 Win10/Win11 上都测试。
- 在“文件名”框手输文件夹路径回车，不会被拦截。
- 超大目录建议自行放到工作线程遍历（使用 FDR_FLAG_NO_EXPAND 取回原始选择，再自行展开）。
