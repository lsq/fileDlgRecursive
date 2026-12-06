// fdr_containers.h 的单元测试。定义 FDR_HOST_TEST 后可在任意平台编译：
//   g++ -std=c++17 -fno-exceptions -fno-rtti -DFDR_HOST_TEST -Isrc test/containers_test.cpp -o ct && ./ct
//   cl /std:c++17 /EHsc /DFDR_HOST_TEST /Isrc test\containers_test.cpp
#ifndef FDR_HOST_TEST
#define FDR_HOST_TEST
#endif
#include <stdio.h>
#include <string>
#include "fdr_containers.h"

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { ++g_fail; printf("  [FAIL] line %d: %s\n", __LINE__, #c); } } while (0)

static std::wstring W(const char* prefix, int i) {
    std::wstring s;
    for (const char* p = prefix; *p; ++p) s.push_back((wchar_t)*p);
    for (wchar_t c : std::to_wstring(i)) s.push_back(c);
    return s;
}

int main() {
    using namespace fdr;

    puts("[1] Vec");
    {
        Vec<int> v;
        for (int i = 0; i < 100000; ++i) CHECK(v.Push(i));
        CHECK(v.n == 100000);
        bool ok = true;
        for (int i = 0; i < 100000; ++i) ok = ok && v.p[i] == i;
        CHECK(ok);
        int a[3] = {7, 8, 9};
        CHECK(v.Append(a, 3) && v.p[100002] == 9);
        Vec<unsigned> z;
        CHECK(z.ResizeZero(1000) && z.n == 1000 && z.p[0] == 0 && z.p[999] == 0);
        CHECK(!v.Append(a, (size_t)-1));          // 溢出被拒绝而不是崩溃
        Vec<int> e;
        CHECK(e.Reserve(0) && e.Append(nullptr, 0));
    }

    puts("[2] PathList: growth, dedupe, content");
    {
        PathList pl;
        const int N = 50000;
        for (int i = 0; i < N; ++i) {
            std::wstring s = W("C:\\dir\\file_", i);
            CHECK(pl.Add(s.c_str(), s.size()) == PathList::kAdded);
        }
        CHECK(pl.Count() == (size_t)N);
        int dup = 0;
        for (int i = 0; i < N; ++i) {              // 全部重复添加 -> 全是 kDup，数量不变
            std::wstring s = W("C:\\dir\\file_", i);
            if (pl.Add(s.c_str(), s.size()) == PathList::kDup) ++dup;
        }
        CHECK(dup == N);
        CHECK(pl.Count() == (size_t)N);
        bool ok = true;                            // 增长/重哈希后内容与顺序保持
        for (int i = 0; i < N; ++i) {
            std::wstring s = W("C:\\dir\\file_", i);
            ok = ok && wcscmp(pl.At(i), s.c_str()) == 0;
        }
        CHECK(ok);
        CHECK(pl.Add(L"c:\\dir\\file_0", 13) == PathList::kAdded);   // 精确匹配：大小写不同视为不同
    }

    puts("[3] PathList: Swap, empty");
    {
        PathList a, b;
        a.Add(L"x", 1); a.Add(L"y", 1);
        a.Swap(b);
        CHECK(a.Count() == 0 && b.Count() == 2);
        CHECK(wcscmp(b.At(1), L"y") == 0);
        CHECK(b.Add(L"x", 1) == PathList::kDup);   // Swap 后哈希表仍有效
    }

    puts("[4] AppendApiPath");
    {
        auto run = [](const std::wstring& in) {
            Vec<wchar_t> v;
            AppendApiPath(v, in.c_str(), in.size());
            return std::wstring(v.p, v.n);
        };
        std::wstring shortp = L"C:\\a\\b";
        CHECK(run(shortp) == shortp);                                   // 短路径不变

        std::wstring longDrive = L"C:\\" + std::wstring(300, L'a');
        CHECK(run(longDrive) == L"\\\\?\\" + longDrive);                // 盘符长路径

        std::wstring longUnc = L"\\\\srv\\share\\" + std::wstring(300, L'a');
        CHECK(run(longUnc) == L"\\\\?\\UNC\\" + longUnc.substr(2));     // UNC 长路径

        std::wstring pre = L"\\\\?\\C:\\" + std::wstring(300, L'a');
        CHECK(run(pre) == pre);                                         // 已有前缀不重复加

        std::wstring rel = std::wstring(300, L'a');
        CHECK(run(rel) == rel);                                         // 相对路径不加前缀
    }

    if (g_fail == 0) puts("\nALL PASSED"); else printf("\n%d FAILED\n", g_fail);
    return g_fail;
}
