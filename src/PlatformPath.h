#pragma once
#ifdef __APPLE__
#include <filesystem>
#include <vector>
#include <cstdio>
#include <cerrno>
#include <cwchar>

inline std::filesystem::path NativePath(const std::wstring& path) { return std::filesystem::path(path); }
inline int CompareNames(const wchar_t* left, const wchar_t* right) { return wcscasecmp(left, right); }
struct DirectoryEntry { std::wstring path; bool file; bool regular() const { return file; } };
struct DirectoryListing { std::vector<DirectoryEntry> entries; int error = 0; };
inline DirectoryListing ListDirectory(const std::wstring& path) {
    namespace fs = std::filesystem;
    DirectoryListing result;
    std::error_code ec;
    fs::directory_iterator it(NativePath(path), ec);
    while (!ec && it != fs::directory_iterator{}) {
        auto status = it->symlink_status(ec);
        if (ec) break;
        result.entries.push_back({it->path().wstring(), fs::is_regular_file(status)});
        it.increment(ec);
    }
    result.error = ec.value();
    return result;
}
inline int RenameExclusive(const std::wstring& source, const std::wstring& target) {
    return renamex_np(NativePath(source).c_str(), NativePath(target).c_str(), RENAME_EXCL) == 0 ? 0 : errno;
}
#else
#include "WindowsPath.h"
inline int CompareNames(const wchar_t* left, const wchar_t* right) { return _wcsicmp(left, right); }
inline auto ListDirectory(const std::wstring& path) { return ReadWindowsDirectory(path); }
inline int RenameExclusive(const std::wstring& source, const std::wstring& target) {
    return MoveFileExW(NativePath(source).c_str(), NativePath(target).c_str(), MOVEFILE_WRITE_THROUGH) ? 0 : GetLastError();
}
#endif
