#pragma once
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>

// 7-Zip owns each stream until its final Release, including streams for auxiliary volumes.
class CFullInFileStream final : public IInStream {
    struct Part { int fd; UInt64 start; UInt64 length; };
    std::vector<Part> parts_;
    UInt64 base_ = 0, size_ = 0, position_ = 0;
    ULONG refs_ = 0;
public:
    ~CFullInFileStream() { for (const auto& part : parts_) close(part.fd); }
    bool Open(const wchar_t* path, UInt64 base = 0, UInt64 length = 0) {
        return Open(std::vector<std::wstring>{path}, base, length);
    }
    bool Open(const std::vector<std::wstring>& paths, UInt64 base, UInt64 length) {
        parts_.reserve(paths.size());
        for (const auto& path : paths) {
            const int fd = open(NativePath(path).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
            if (fd < 0) return false;
            struct stat info{};
            if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size < 0 || UInt64(info.st_size) > INT64_MAX - size_) {
                close(fd);
                return false;
            }
            parts_.push_back({fd, size_, UInt64(info.st_size)});
            size_ += info.st_size;
        }
        if (base > size_ || length > size_ - base) return false;
        base_ = base;
        size_ = length ? length : size_ - base;
        return true;
    }
    STDMETHOD(QueryInterface)(REFIID iid, void** out) noexcept {
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IInStream && iid != IID_ISequentialInStream) return E_NOINTERFACE;
        *out = static_cast<IInStream*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHOD_(ULONG, AddRef)() noexcept { return ++refs_; }
    STDMETHOD_(ULONG, Release)() noexcept { const auto n = --refs_; if (!n) delete this; return n; }
    STDMETHOD(Read)(void* data, UInt32 size, UInt32* processed) noexcept {
        if (processed) *processed = 0;
        if (position_ >= size_ || !size) return S_OK;
        const auto at = base_ + position_;
        const auto part = std::lower_bound(parts_.begin(), parts_.end(), at,
            [](const Part& p, UInt64 pos) { return p.start + p.length <= pos; });
        if (part == parts_.end()) return E_FAIL;
        const auto count = std::min<UInt64>({size, size_ - position_, part->start + part->length - at});
        ssize_t n;
        do { n = pread(part->fd, data, count, at - part->start); } while (n < 0 && errno == EINTR);
        if (n <= 0) return E_FAIL;
        position_ += n;
        if (processed) *processed = static_cast<UInt32>(n);
        return S_OK;
    }
    STDMETHOD(Seek)(Int64 offset, UInt32 origin, UInt64* result) noexcept {
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        const auto start = Int64(origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? position_ : size_);
        if (offset < -start || offset > INT64_MAX - start) return STG_E_INVALIDFUNCTION;
        position_ = start + offset;
        if (result) *result = position_;
        return S_OK;
    }
};
using CSimpleInFileStream = CFullInFileStream;

class CFullOutFileStream final : public IOutStream {
    int fd_ = -1;
    ULONG refs_ = 0;
public:
    ~CFullOutFileStream() { if (fd_ >= 0) close(fd_); }
    bool Create(const wchar_t* path, bool truncate = true) {
        const auto file = NativePath(path);
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        if (ec) { errno = ec.value(); return false; }
        fd_ = open(file.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_CREAT | (truncate ? O_TRUNC : O_EXCL), 0600);
        return fd_ >= 0;
    }
    STDMETHOD(QueryInterface)(REFIID iid, void** out) noexcept {
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IOutStream && iid != IID_ISequentialOutStream) return E_NOINTERFACE;
        *out = static_cast<IOutStream*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHOD_(ULONG, AddRef)() noexcept { return ++refs_; }
    STDMETHOD_(ULONG, Release)() noexcept { const auto n = --refs_; if (!n) delete this; return n; }
    STDMETHOD(Write)(const void* data, UInt32 size, UInt32* processed) noexcept {
        if (processed) *processed = 0;
        ssize_t n;
        do { n = write(fd_, data, size); } while (n < 0 && errno == EINTR);
        if (n < 0 || (size && !n)) return HRESULT_FROM_WIN32(errno);
        if (processed) *processed = static_cast<UInt32>(n);
        return S_OK;
    }
    STDMETHOD(Seek)(Int64 offset, UInt32 origin, UInt64* result) noexcept {
        if (origin > STREAM_SEEK_END) return STG_E_INVALIDFUNCTION;
        const auto pos = lseek(fd_, offset, origin);
        if (pos < 0) return STG_E_INVALIDFUNCTION;
        if (result) *result = pos;
        return S_OK;
    }
    STDMETHOD(SetSize)(UInt64 size) noexcept {
        return size <= INT64_MAX && !ftruncate(fd_, size) ? S_OK : E_FAIL;
    }
};
using CSimpleOutFileStream = CFullOutFileStream;
