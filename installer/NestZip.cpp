// Native entry point for the single-file Windows download. The bundled user
// installer owns shortcuts, Explorer registration and uninstall bookkeeping.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <winver.h>
#include <wrl/client.h>
#include <filesystem>
#include <string>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace fs = std::filesystem;
namespace {
const wchar_t uninstallKey[] = LR"(Software\Microsoft\Windows\CurrentVersion\Uninstall\{B8A0B7C1-7C5D-4B3A-9E1F-2A3B4C5D6E7F}_is1)";

fs::path InstalledDirectory() {
    wchar_t path[32768]{};
    DWORD bytes = sizeof(path);
    if (RegGetValueW(HKEY_CURRENT_USER, uninstallKey, L"InstallLocation", RRF_RT_REG_SZ,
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
        if (FAILED(TaskDialogIndirect(&dialog, &action, nullptr, nullptr)) || action == IDCANCEL) return false;
        if (action == IDYES) return true;
        ComPtr<IFileOpenDialog> picker;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker)))) return false;
        picker->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        if (FAILED(picker->Show(nullptr))) continue;
        ComPtr<IShellItem> item;
        PWSTR selected = nullptr;
        if (SUCCEEDED(picker->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &selected))) {
            directory = selected;
            CoTaskMemFree(selected);
            if (_wcsicmp(directory.filename().c_str(), L"NestZip") != 0) directory /= L"NestZip";
        }
    }
}

int Run(const fs::path& executable, const std::wstring& arguments, bool wait) {
    std::wstring command = L"\"" + executable.wstring() + L"\" " + arguments;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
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

int Install(const fs::path& directory) {
    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(201), RT_RCDATA);
    if (!resource) return 1;
    DWORD size = SizeofResource(nullptr, resource);
    const void* contents = LockResource(LoadResource(nullptr, resource));
    if (!contents || !size) return 1;

    GUID id{};
    wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, ARRAYSIZE(name))) return 1;
    const auto temporary = fs::temp_directory_path() / (std::wstring(L"NestZip-") + name);
    if (!fs::create_directory(temporary)) return 1;
    const auto setup = temporary / L"Install.exe";
    HANDLE file = CreateFileW(setup.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    int result = 1;
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        const bool saved = WriteFile(file, contents, size, &written, nullptr) && written == size;
        CloseHandle(file);
        if (saved) {
            result = Run(setup, L"/VERYSILENT /NORESTART /NOCLOSEAPPLICATIONS /SUPPRESSMSGBOXES /DIR=\"" +
                         directory.wstring() + L"\"", true);
        }
        DeleteFileW(setup.c_str());
    }
    RemoveDirectoryW(temporary.c_str());
    return result;
}

int Start(const std::wstring& args, bool silent) {
    wchar_t self[32768]{};
    if (!GetModuleFileNameW(nullptr, self, ARRAYSIZE(self))) return 1;
    const auto version = FileVersion(self);
    if (!version) return 1;
    auto directory = InstalledDirectory();
    const bool first = directory.empty();
    if (first) {
        PWSTR local = nullptr;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) return 1;
        directory = fs::path(local) / L"Programs" / L"NestZip";
        CoTaskMemFree(local);
        if (!silent && !ChooseDirectory(directory)) return 0;
    }
    const auto app = directory / L"7ZipContextApp.exe";
    if (!directory.is_absolute() || (first && fs::exists(directory) && !fs::is_empty(directory))) return 1;
    if (first || FileVersion(app) < version) {
        if (Install(directory) != 0 || FileVersion(app) < version) return 1;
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
    } catch (const fs::filesystem_error&) {
        result = 1;
    }
    if (result && !silent && args != L"--smoke-test") {
        MessageBoxW(nullptr, L"无法安装或启动 NestZip。请退出正在运行的 NestZip，并确认安装位置可写。",
                    L"NestZip", MB_OK | MB_ICONERROR);
    }
    CoUninitialize();
    return result;
}
