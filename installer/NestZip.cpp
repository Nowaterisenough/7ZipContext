// Self-contained Win32 bootstrap. Qt is loaded only by the installed application.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0a00
#include <windows.h>
#include <bcrypt.h>
#include <commctrl.h>
#include <shlobj.h>
#include <winver.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>
#include "LzmaDec.h"

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace fs = std::filesystem;
namespace {
// Retain the original product identity and custom install directory on upgrade.
const wchar_t uninstallKey[] = LR"(Software\Microsoft\Windows\CurrentVersion\Uninstall\{B8A0B7C1-7C5D-4B3A-9E1F-2A3B4C5D6E7F}_is1)";

struct RuntimeFile {
    WORD resource;
    const wchar_t* path;
    ULONG size;
    BYTE sha256[32];
};
const RuntimeFile runtime[] = {
#include "Runtime.inc"
};

void Require(bool ok) {
    if (!ok) throw std::runtime_error("NestZip installation failed");
}

void Extract(const RuntimeFile& file, const fs::path& destination) {
    const auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(file.resource), RT_RCDATA);
    Require(resource != nullptr);
    const auto bytes = static_cast<const Byte*>(LockResource(LoadResource(nullptr, resource)));
    const DWORD size = SizeofResource(nullptr, resource);
    // LZMA-Alone starts with the decoder properties and an eight-byte length.
    constexpr DWORD header = LZMA_PROPS_SIZE + 8;
    Require(bytes && size > header);
    const ISzAlloc allocator{
        [](ISzAllocPtr, size_t length) { return std::malloc(length); },
        [](ISzAllocPtr, void* data) { std::free(data); }
    };
    std::vector<Byte> buffer(file.size ? file.size : 1);
    SizeT packed = size - header;
    SizeT unpacked = file.size;
    ELzmaStatus status;
    Require(LzmaDecode(buffer.data(), &unpacked, bytes + header, &packed, bytes, LZMA_PROPS_SIZE,
                       LZMA_FINISH_END, &status, &allocator) == SZ_OK);
    Require(unpacked == file.size && packed == size - header && status == LZMA_STATUS_FINISHED_WITH_MARK);
    BYTE digest[32];
    Require(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, buffer.data(), file.size, digest, sizeof(digest)) == 0);
    Require(std::memcmp(digest, file.sha256, sizeof(digest)) == 0);
    fs::create_directories(destination.parent_path());
    std::ofstream output(destination, std::ios::binary);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.write(reinterpret_cast<const char*>(buffer.data()), file.size);
    output.close();
}

std::wstring InstallationValue(const wchar_t* name) {
    wchar_t path[32768]{};
    DWORD bytes = sizeof(path);
    if (RegGetValueW(HKEY_CURRENT_USER, uninstallKey, name, RRF_RT_REG_SZ,
                     nullptr, path, &bytes) != ERROR_SUCCESS) return {};
    return path;
}

ULONGLONG FileVersion(const fs::path& path) {
    DWORD ignored = 0;
    DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (!size) return 0;
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return 0;
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || length < sizeof(*info)) return 0;
    return (ULONGLONG(info->dwFileVersionMS) << 32) | info->dwFileVersionLS;
}

bool ChooseDirectory(fs::path& directory) {
    using Microsoft::WRL::ComPtr;
    const bool chinese = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
    const TASKDIALOG_BUTTON buttons[] = {
        {IDYES, chinese ? L"安装" : L"Install"},
        {IDNO, chinese ? L"更改位置…" : L"Change folder…"}
    };
    TASKDIALOGCONFIG dialog{sizeof(dialog)};
    dialog.dwFlags = TASKDIALOG_FLAGS(TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT);
    dialog.pszWindowTitle = L"NestZip";
    dialog.pszMainInstruction = chinese ? L"将 NestZip 安装到此文件夹？" : L"Install NestZip in this folder?";
    dialog.pszFooter = chinese ? L"安装后可以删除下载的 EXE 文件。" : L"You can delete the downloaded file after installation.";
    dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    dialog.cButtons = ARRAYSIZE(buttons);
    dialog.pButtons = buttons;
    dialog.nDefaultButton = IDYES;
    for (;;) {
        dialog.pszContent = directory.c_str();
        int action = IDCANCEL;
        Require(SUCCEEDED(TaskDialogIndirect(&dialog, &action, nullptr, nullptr)));
        if (action == IDCANCEL) return false;
        if (action == IDYES) return true;
        ComPtr<IFileOpenDialog> picker;
        Require(SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker))));
        picker->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        picker->SetTitle(chinese ? L"选择 NestZip 安装位置" : L"Choose where to install NestZip");
        picker->SetOkButtonLabel(chinese ? L"安装" : L"Install");
        if (FAILED(picker->Show(nullptr))) continue;
        ComPtr<IShellItem> item;
        PWSTR selected = nullptr;
        if (SUCCEEDED(picker->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &selected))) {
            directory = selected;
            CoTaskMemFree(selected);
            if (_wcsicmp(directory.filename().c_str(), L"NestZip") != 0) directory /= L"NestZip";
            return true;
        }
    }
}

int Run(const fs::path& executable, const std::wstring& arguments, bool wait) {
    std::wstring command = L"\"" + executable.wstring() + L"\" " + arguments;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        executable.parent_path().c_str(), &startup, &process)) return 1;
    CloseHandle(process.hThread);
    DWORD code = 0;
    if (wait) {
        WaitForSingleObject(process.hProcess, INFINITE);
        if (!GetExitCodeProcess(process.hProcess, &code)) code = 1;
    }
    CloseHandle(process.hProcess);
    return static_cast<int>(code);
}

fs::path KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    Require(SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &path)));
    fs::path result(path);
    CoTaskMemFree(path);
    return result;
}

fs::path PowerShell() {
    wchar_t system[MAX_PATH];
    const UINT length = GetSystemDirectoryW(system, ARRAYSIZE(system));
    Require(length && length < ARRAYSIZE(system));
    return fs::path(system) / L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
}

std::wstring ScriptArguments(const fs::path& script) {
    return L"-NoProfile -NonInteractive -WindowStyle Hidden -ExecutionPolicy Bypass -File \"" + script.wstring() + L"\"";
}

void CreateShortcut(const fs::path& app, const fs::path& shortcut) {
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    Require(SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))));
    Require(SUCCEEDED(link->SetPath(app.c_str())));
    Require(SUCCEEDED(link->SetWorkingDirectory(app.parent_path().c_str())));
    Require(SUCCEEDED(link->SetIconLocation(app.c_str(), 0)));
    Microsoft::WRL::ComPtr<IPersistFile> persist;
    Require(SUCCEEDED(link.As(&persist)));
    Require(SUCCEEDED(persist->Save(shortcut.c_str(), TRUE)));
}

// Record only the values we touch so a failed upgrade can restore the previous
// uninstall command and Explorer actions, including a legacy installation.
struct Registration {
    struct Value {
        std::wstring key;
        const wchar_t* name;
        std::wstring original;
        bool existed;
    };
    std::vector<Value> changes;

    void Set(const std::wstring& key, const wchar_t* name, const std::wstring& value) {
        wchar_t prior[32768];
        DWORD bytes = sizeof(prior);
        auto status = RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr, prior, &bytes);
        Require(status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND);
        changes.push_back({key, name, status == ERROR_SUCCESS ? prior : L"", status == ERROR_SUCCESS});
        const DWORD size = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
        Require(RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_SZ, value.c_str(), size) == ERROR_SUCCESS);
    }

    ~Registration() {
        for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
            if (it->existed) {
                const DWORD bytes = static_cast<DWORD>((it->original.size() + 1) * sizeof(wchar_t));
                RegSetKeyValueW(HKEY_CURRENT_USER, it->key.c_str(), it->name, REG_SZ, it->original.c_str(), bytes);
            } else {
                RegDeleteKeyValueW(HKEY_CURRENT_USER, it->key.c_str(), it->name);
            }
        }
    }
};

void Register(const fs::path& app, ULONGLONG version, const fs::path& shortcut) {
    const auto folder = app.parent_path();
    const auto command = L"\"" + app.wstring() + L"\" ";
    const auto icon = app.wstring() + L",0";
    const auto uninstall = L"\"" + PowerShell().wstring() + L"\" " + ScriptArguments(folder / L"Uninstall-NestZip.ps1");
    const auto displayVersion = std::to_wstring(version >> 48) + L"." + std::to_wstring((version >> 32) & 65535) +
                                L"." + std::to_wstring((version >> 16) & 65535);
    Registration registration;
    const auto set = [&](const std::wstring& key, const wchar_t* name, const std::wstring& value) {
        registration.Set(key, name, value);
    };
    for (const auto kind : {L"*", L"Directory"}) {
        const auto key = std::wstring(L"Software\\Classes\\") + kind + L"\\shell\\7ZipContext";
        set(key, L"MUIVerb", L"NestZip");
        set(key, L"Icon", icon);
        set(key, L"SubCommands", L"");
        set(key + L"\\shell\\extract", nullptr, L"解压并整理…");
        set(key + L"\\shell\\extract\\command", nullptr, command + L"--extract \"%1\"");
        set(key + L"\\shell\\compress", nullptr, L"添加到压缩包…");
        set(key + L"\\shell\\compress\\command", nullptr, command + L"--compress \"%1\"");
    }
    set(uninstallKey, L"DisplayName", L"NestZip");
    set(uninstallKey, L"DisplayIcon", icon);
    set(uninstallKey, L"DisplayVersion", displayVersion);
    set(uninstallKey, L"Publisher", L"7ZipContext");
    set(uninstallKey, L"UninstallString", uninstall);
    set(uninstallKey, L"QuietUninstallString", uninstall + L" -Quiet");
    set(uninstallKey, L"InstallLocation", folder.wstring());
    CreateShortcut(app, shortcut);
    registration.changes.clear();
}

void CheckPath(fs::path path) {
    while (!path.empty()) {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES) Require(!(attributes & FILE_ATTRIBUTE_REPARSE_POINT));
        if (path == path.root_path()) break;
        path = path.parent_path();
    }
}

struct Handle {
    HANDLE value;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

struct InstallMutex {
    Handle handle{CreateMutexW(nullptr, FALSE, L"Local\\NestZip.UserInstall")};
    InstallMutex() {
        Require(handle.value != nullptr);
        const auto acquired = WaitForSingleObject(handle.value, INFINITE);
        Require(acquired == WAIT_OBJECT_0 || acquired == WAIT_ABANDONED);
    }
    ~InstallMutex() { ReleaseMutex(handle.value); }
};

void Install(const fs::path& directory, ULONGLONG version, bool first) {
    const auto app = directory / L"7ZipContextApp.exe";
    const auto shortcut = KnownFolder(FOLDERID_Programs) / L"NestZip.lnk";
    const auto lockPath = directory / L".7zipcontext-update.lock";
    CheckPath(lockPath);
    fs::create_directories(directory);
    Handle lock{CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr)};
    Require(lock.value != INVALID_HANDLE_VALUE);
    if (fs::exists(app)) {
        Handle writable{CreateFileW(app.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
        Require(writable.value != INVALID_HANDLE_VALUE);
    }
    const auto oldUninstaller = directory / L"unins000.exe";
    const bool migrating = !first && InstallationValue(L"UninstallString") == L"\"" + oldUninstaller.wstring() + L"\"";
    GUID id{};
    wchar_t name[40]{};
    Require(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, name, ARRAYSIZE(name)));
    const auto stage = directory / (std::wstring(L".7zipcontext-install-") + name);
    const auto backup = stage / L"old";
    const auto incoming = stage / L"new";
    std::vector<fs::path> installed, saved, createdDirectories;
    installed.reserve(std::size(runtime));
    saved.reserve(std::size(runtime));
    Require(fs::create_directory(stage));
    std::error_code ignored;
    try {
        for (const auto& file : runtime) {
            CheckPath(directory / file.path);
            Require(!fs::is_directory(directory / file.path));
            Extract(file, incoming / file.path);
        }
        Require(FileVersion(incoming / app.filename()) == version);
        for (const auto& file : runtime) {
            const fs::path relative(file.path);
            const auto path = directory / relative;
            auto parent = path.parent_path();
            while (parent != directory && !fs::exists(parent)) {
                createdDirectories.push_back(parent);
                parent = parent.parent_path();
            }
            fs::create_directories(path.parent_path());
            if (fs::exists(path)) {
                Require(!first && fs::is_regular_file(path));
                fs::create_directories((backup / relative).parent_path());
                fs::rename(path, backup / relative);
                saved.push_back(relative);
            }
            fs::rename(incoming / relative, path);
            installed.push_back(relative);
        }
        Require(FileVersion(app) == version);
        Register(app, version, shortcut);
    } catch (...) {
        for (const auto& path : installed) fs::remove(directory / path, ignored);
        for (const auto& path : saved) fs::rename(backup / path, directory / path);
        std::sort(createdDirectories.rbegin(), createdDirectories.rend());
        for (const auto& path : createdDirectories) fs::remove(path, ignored);
        fs::remove_all(stage, ignored);
        throw;
    }
    fs::remove_all(stage, ignored);
    if (migrating) {
        fs::remove(oldUninstaller, ignored);
        fs::remove(directory / L"unins000.dat", ignored);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    // Optional Windows 11 sparse integration is independent of the desktop app.
    Run(PowerShell(), ScriptArguments(directory / L"register.ps1"), false);
}

int Start(const std::wstring& args, bool silent) {
    wchar_t self[32768]{};
    if (!GetModuleFileNameW(nullptr, self, ARRAYSIZE(self))) return 1;
    const auto version = FileVersion(self);
    if (!version) return 1;
    InstallMutex instance;
    fs::path directory = InstallationValue(L"InstallLocation");
    if (directory.has_relative_path() && !directory.has_filename()) directory = directory.parent_path();
    const bool first = directory.empty();
    if (first) {
        directory = KnownFolder(FOLDERID_LocalAppData) / L"Programs" / L"NestZip";
        if (!silent && !ChooseDirectory(directory)) return 0;
    }
    const auto app = directory / L"7ZipContextApp.exe";
    if (!directory.is_absolute() || (first && fs::exists(directory) && !fs::is_empty(directory))) return 1;
    const auto current = FileVersion(app);
    if (first || current < version || (current == version && !fs::exists(directory / L"Uninstall-NestZip.ps1"))) {
        Install(directory, version, first);
    }
    if (silent) return 0;
    return Run(app, args, args == L"--smoke-test");
}
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR commandLine, int) {
    const std::wstring args(commandLine);
    const bool silent = args == L"/VERYSILENT" || args == L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART";
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    int result = 1;
    try {
        result = Start(args, silent);
    } catch (const std::exception&) {
        result = 1;
    }
    if (result && !silent && args != L"--smoke-test") {
        MessageBoxW(nullptr, L"无法安装或启动 NestZip。请退出正在运行的 NestZip，并确认安装位置可写。",
                    L"NestZip", MB_OK | MB_ICONERROR);
    }
    CoUninitialize();
    return result;
}
