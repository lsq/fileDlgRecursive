#pragma once
// 无 STL、无异常的小型容器与路径工具。
//  - Mem        : 堆分配（Windows 下用 HeapAlloc；定义 FDR_HOST_TEST 时用 malloc，便于在任意平台做单元测试）
//  - Vec<T>     : POD 动态数组，分配失败返回 false，不抛异常
//  - PathList   : 路径池 + 哈希去重（精确匹配），结果的底层存储
//  - AppendApiPath : 超长路径自动加 \\?\ 前缀
#include <stddef.h>
#include <string.h>
#include <wchar.h>
#ifdef FDR_HOST_TEST
#  include <stdlib.h>
#else
#  include <windows.h>
#endif

namespace fdr {

struct Mem {
#ifdef FDR_HOST_TEST
    static void* Alloc(size_t n)            { return malloc(n); }
    static void* Realloc(void* p, size_t n) { return realloc(p, n); }
    static void  Free(void* p)              { free(p); }
#else
    static void* Alloc(size_t n)            { return HeapAlloc(GetProcessHeap(), 0, n); }
    static void* Realloc(void* p, size_t n) { return p ? HeapReAlloc(GetProcessHeap(), 0, p, n)
                                                       : HeapAlloc(GetProcessHeap(), 0, n); }
    static void  Free(void* p)              { if (p) HeapFree(GetProcessHeap(), 0, p); }
#endif
};

// ---------------------------------------------------------------- Vec
template <class T>
struct Vec {
    static const size_t kMax = ((size_t)-1) / sizeof(T);

    T*     p   = nullptr;
    size_t n   = 0;
    size_t cap = 0;

    Vec() {}
    ~Vec() { Mem::Free(p); }
    Vec(const Vec&) = delete;
    Vec& operator=(const Vec&) = delete;

    bool Reserve(size_t want) {
        if (want <= cap) return true;
        size_t nc = cap ? cap : 16;
        while (nc < want) {
            if (nc > kMax / 2) return false;
            nc *= 2;
        }
        void* q = Mem::Realloc(p, nc * sizeof(T));
        if (!q) return false;
        p = static_cast<T*>(q);
        cap = nc;
        return true;
    }
    bool Push(const T& v) {
        if (!Reserve(n + 1)) return false;
        p[n++] = v;
        return true;
    }
    bool Append(const T* s, size_t k) {
        if (k > kMax - n) return false;
        if (!Reserve(n + k)) return false;
        if (k) memcpy(p + n, s, k * sizeof(T));
        n += k;
        return true;
    }
    bool ResizeZero(size_t m) {
        if (!Reserve(m)) return false;
        if (m > n) memset(p + n, 0, (m - n) * sizeof(T));
        n = m;
        return true;
    }
    void Swap(Vec& o) {
        T* tp = p;       p = o.p;       o.p = tp;
        size_t t = n;    n = o.n;       o.n = t;
        t = cap;         cap = o.cap;   o.cap = t;
    }
};

inline bool AppendZ(Vec<wchar_t>& v, const wchar_t* s) { return v.Append(s, wcslen(s)); }

// ------------------------------------------------------------- PathList
class PathList {
public:
    enum Res { kAdded, kDup, kOom };

    Vec<wchar_t>  pool;     // 所有路径，各自以 NUL 结尾
    Vec<size_t>   offs;     // 第 i 条路径在 pool 中的偏移
    Vec<unsigned> hashes;   // 第 i 条路径的哈希
    Vec<unsigned> table;    // 开放寻址哈希表：0 = 空，否则 = 下标 + 1

    size_t Count() const { return offs.n; }
    const wchar_t* At(size_t i) const { return pool.p + offs.p[i]; }

    // s 必须以 NUL 结尾且 len == wcslen(s)；s 不能指向本对象内部
    Res Add(const wchar_t* s, size_t len) {
        const unsigned h = Hash(s, len);
        if (table.n == 0 || (offs.n + 1) * 2 > table.n) {
            size_t nc = table.n ? table.n * 2 : 64;
            if (nc < table.n || !Rehash(nc)) return kOom;
        }
        const size_t mask = table.n - 1;
        size_t k = h & mask;
        while (table.p[k]) {
            size_t idx = table.p[k] - 1;
            if (hashes.p[idx] == h && wcscmp(At(idx), s) == 0) return kDup;
            k = (k + 1) & mask;
        }
        if (!pool.Reserve(pool.n + len + 1) || !offs.Reserve(offs.n + 1) ||
            !hashes.Reserve(hashes.n + 1))
            return kOom;
        const size_t off = pool.n;
        pool.Append(s, len);          // 已 Reserve，不会失败
        pool.Push(0);
        offs.Push(off);
        hashes.Push(h);
        table.p[k] = (unsigned)offs.n;
        return kAdded;
    }

    void Swap(PathList& o) {
        pool.Swap(o.pool); offs.Swap(o.offs);
        hashes.Swap(o.hashes); table.Swap(o.table);
    }

private:
    static unsigned Hash(const wchar_t* s, size_t n) {    // FNV-1a
        unsigned h = 2166136261u;
        for (size_t i = 0; i < n; ++i) { h ^= (unsigned)s[i]; h *= 16777619u; }
        return h;
    }
    bool Rehash(size_t newCap) {                           // newCap 必须是 2 的幂
        Vec<unsigned> nt;
        if (!nt.ResizeZero(newCap)) return false;
        const size_t mask = newCap - 1;
        for (size_t i = 0; i < offs.n; ++i) {
            size_t k = hashes.p[i] & mask;
            while (nt.p[k]) k = (k + 1) & mask;
            nt.p[k] = (unsigned)(i + 1);
        }
        table.Swap(nt);
        return true;
    }
};

// ------------------------------------------------------------ 长路径
static const size_t kLongPathThreshold = 240;

inline bool IsAsciiAlpha(wchar_t c) { return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z'); }

// 追加“可交给 Win32 API 的路径”：>= 240 字符的盘符路径/UNC 路径加 \\?\ 前缀；
// 已有前缀、较短路径、相对路径原样追加。不追加结尾 NUL。
inline bool AppendApiPath(Vec<wchar_t>& out, const wchar_t* p, size_t len) {
    const bool hasPrefix = len >= 4 && p[0] == L'\\' && p[1] == L'\\' &&
                           (p[2] == L'?' || p[2] == L'.') && p[3] == L'\\';
    if (len >= kLongPathThreshold && !hasPrefix) {
        if (IsAsciiAlpha(p[0]) && p[1] == L':' && p[2] == L'\\')
            return AppendZ(out, L"\\\\?\\") && out.Append(p, len);
        if (p[0] == L'\\' && p[1] == L'\\')
            return AppendZ(out, L"\\\\?\\UNC\\") && out.Append(p + 2, len - 2);
    }
    return out.Append(p, len);
}

} // namespace fdr
