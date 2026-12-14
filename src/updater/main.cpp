// Run a copy outside the install directory. No Qt or app-local DLLs may be
// loaded by the process replacing the Windows portable distribution.
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <cerrno>
#include <csignal>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Path = fs::path;
using Clock = std::chrono::steady_clock;

void require(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

Path helperPath() {
#ifdef _WIN32
    std::vector<wchar_t> buffer(32768);
    auto size = GetModuleFileNameW(nullptr, buffer.data(), DWORD(buffer.size()));
    require(size && size < buffer.size(), "Cannot locate updater.");
#else
    std::vector<char> buffer(4096);
    auto size = uint32_t(buffer.size());
    require(_NSGetExecutablePath(buffer.data(), &size) == 0, "Cannot locate updater.");
#endif
    return fs::canonical(buffer.data());
}

bool waitForExit(int pid) {
#ifdef _WIN32
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, DWORD(pid));
    if (!process) return GetLastError() == ERROR_INVALID_PARAMETER; // Already exited.
    const auto result = WaitForSingleObject(process, 60000);
    CloseHandle(process);
    return result == WAIT_OBJECT_0;
#else
    const auto deadline = Clock::now() + 60s;
    while (Clock::now() < deadline) {
        if (kill(pid, 0) != 0) return errno == ESRCH; // Probe only, never terminate.
        std::this_thread::sleep_for(100ms);
    }
    return false;
#endif
}

bool launch(const Path &target, bool checkStartup) {
#ifdef _WIN32
    const auto exe = target / "FrameViewer.exe";
    auto command = L"\"" + exe.wstring() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, target.c_str(), &startup, &process))
        return false;
    CloseHandle(process.hThread);
    const bool started = !checkStartup || WaitForSingleObject(process.hProcess, 2000) == WAIT_TIMEOUT;
    CloseHandle(process.hProcess);
    return started;
#else
    const auto exe = target / "Contents/MacOS/FrameViewer";
    char *args[] = {const_cast<char *>(exe.c_str()), nullptr};
    pid_t child;
    if (posix_spawn(&child, exe.c_str(), nullptr, nullptr, args, environ) != 0) return false;
    if (!checkStartup) return true;
    const auto deadline = Clock::now() + 2s;
    do {
        std::this_thread::sleep_for(50ms);
        const auto result = waitpid(child, nullptr, WNOHANG);
        if (result > 0 || (result < 0 && errno != EINTR)) return false;
    } while (Clock::now() < deadline);
    return true;
#endif
}

void report(const Path &file, const char *message) {
#ifdef _WIN32
    FILE *out = _wfopen(file.c_str(), L"wbx");
#else
    FILE *out = std::fopen(file.c_str(), "wbx");
#endif
    if (out) {
        std::fputs(message, out);
        std::fclose(out);
    }
}

#ifdef _WIN32
// Walk every component. Directory junctions, not just symbolic links, could
// otherwise redirect a move outside the portable installation.
bool present(const Path &base, const Path &relative, bool directory = false) {
    auto path = base;
    for (auto part = relative.begin(); part != relative.end(); ++part) {
        path /= *part;
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const auto error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return false;
            throw std::runtime_error("Cannot inspect update path.");
        }
        require(!(attributes & FILE_ATTRIBUTE_REPARSE_POINT), "Refusing an update through a junction or link.");
        require(bool(attributes & FILE_ATTRIBUTE_DIRECTORY) == (directory || std::next(part) != relative.end()),
                "Unexpected file or directory in package path.");
    }
    return true;
}

struct WindowsLess {
    bool operator()(const Path &a, const Path &b) const {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
};

Path member(const std::string &line) {
    require(!line.empty() && line.size() < 32768 && line.front() != '/' && line.back() != '/' &&
                line.find("//") == line.npos && line.find_first_of("\\:\"?*<>|") == line.npos &&
                std::none_of(line.begin(), line.end(), [](unsigned char c) { return c < 32; }),
            "Invalid package manifest path.");
    std::wstring value(line.size(), L'\0');
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line.data(), int(line.size()),
                                value.data(), int(value.size()));
    require(n > 0, "Invalid manifest encoding.");
    value.resize(n);
    Path path(value);
    for (const auto &part : path) {
        const auto &s = part.native();
        require(!s.empty() && s.back() != L' ' && s.back() != L'.', "Invalid package component.");
        auto name = s.substr(0, s.find(L'.'));
        for (auto &c : name)
            if (c >= L'a' && c <= L'z') c -= L'a' - L'A';
        require(name != L"CON" && name != L"PRN" && name != L"AUX" && name != L"NUL" &&
                    !(name.size() == 4 && (name.starts_with(L"COM") || name.starts_with(L"LPT")) &&
                      std::wstring_view(L"0123456789¹²³").find(name.back()) != std::wstring_view::npos),
                "Reserved Windows device name.");
    }
    return path.make_preferred();
}

using Manifest = std::set<Path, WindowsLess>;
Manifest manifest(const Path &root) {
    const auto name = "FrameViewer-files.txt";
    require(present(root, name) && fs::file_size(root / name) <= 1024 * 1024, "Invalid package manifest.");
    std::ifstream in(root / name, std::ios::binary);
    Manifest list;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        require(list.insert(member(line)).second && list.size() <= 8192, "Duplicate or excessive package files.");
    }
    require(in.eof() && !in.bad(), "Cannot read package manifest.");
    for (auto required : {name, "FrameViewer.exe", "FrameViewerUpdater.exe", "FrameViewer-version.txt"}) {
        const auto entry = list.find(required);
        require(entry != list.end() && *entry == required && present(root, required), "Incomplete FrameViewer installation.");
    }
    return list;
}

void moveFile(const Path &from, const Path &to, const Path &file) {
    require(present(from, file) && !present(to, file), "Destination is occupied or source is missing.");
    fs::create_directories((to / file).parent_path());
    // MoveFileW never overwrites an existing file, including one created after validation.
    // Releasing a process image can lag the signalled process handle slightly.
    const auto source = from / file, destination = to / file;
    for (int attempt = 0; !MoveFileW(source.c_str(), destination.c_str()); ++attempt) {
        const auto error = GetLastError();
        require(attempt < 5 && (error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED),
                "Cannot move a package file.");
        std::this_thread::sleep_for(100ms);
    }
}

bool isInstallation(const Path &target) {
    return present(target.parent_path(), target.filename(), true) && present(target, "FrameViewer.exe");
}

void install(const Path &target, const Path &stage, bool &restart) {
    const auto payload = stage / "payload", backup = stage / "backup";
    const auto current = manifest(target), next = manifest(payload);
    std::vector<Path> oldFiles, newFiles;
    for (const auto &file : current)
        if (present(target, file)) oldFiles.push_back(file);
    for (const auto &file : next) {
        require(present(payload, file), "Update payload is incomplete.");
        require(current.contains(file) || !present(target, file), "An unmanaged file would be overwritten.");
        newFiles.push_back(file);
    }
    // Disable the old executable first, then publish the new one last.
    std::iter_swap(oldFiles.begin(), std::find(oldFiles.begin(), oldFiles.end(), Path("FrameViewer.exe")));
    std::iter_swap(newFiles.end() - 1, std::find(newFiles.begin(), newFiles.end(), Path("FrameViewer.exe")));
    require(fs::create_directory(backup), "Backup directory already exists.");
    size_t saved = 0, installed = 0;
    restart = false;
    try {
        for (; saved < oldFiles.size(); ++saved) moveFile(target, backup, oldFiles[saved]);
        for (; installed < newFiles.size(); ++installed) moveFile(payload, target, newFiles[installed]);
        require(launch(target, true), "Updated FrameViewer failed to start.");
    } catch (...) {
        try {
            while (installed) moveFile(target, payload, newFiles[--installed]);
            while (saved) moveFile(backup, target, oldFiles[--saved]);
            restart = true;
        } catch (...) {
            throw std::runtime_error("Could not restore all files. Original files are retained in backup.");
        }
        throw;
    }
    // Do not recursively remove staging trees. Only discard known backup files
    // and empty directories, leaving any unexpected content untouched.
    std::error_code ignored;
    auto prune = [&](Path dir) {
        while (dir != stage && fs::remove(dir, ignored)) dir = dir.parent_path();
    };
    for (const auto &file : oldFiles) {
        const auto copy = backup / file;
        if (fs::remove(copy, ignored)) prune(copy.parent_path());
    }
    for (const auto &file : newFiles) prune((payload / file).parent_path());
}

#else
bool directory(const Path &path) {
    return fs::is_directory(fs::symlink_status(path));
}

bool isInstallation(const Path &target) {
    const auto contents = target / "Contents";
    return target.extension() == ".app" && directory(target) && directory(contents) &&
           directory(contents / "MacOS") && fs::is_regular_file(fs::symlink_status(contents / "MacOS/FrameViewer")) &&
           fs::is_regular_file(fs::symlink_status(contents / "Info.plist"));
}

void install(const Path &target, const Path &stage, bool &restart) {
    const auto candidate = stage / "payload/FrameViewer.app";
    require(isInstallation(candidate), "Missing or invalid FrameViewer application bundle.");
    const auto old = target / "Contents", replacement = candidate / "Contents";
    // One same-volume operation keeps the .app's Finder identity and original contents intact.
    require(renamex_np(old.c_str(), replacement.c_str(), RENAME_SWAP) == 0, "Cannot swap application contents.");
    restart = false;
    if (!launch(target, true)) {
        require(renamex_np(old.c_str(), replacement.c_str(), RENAME_SWAP) == 0,
                "Cannot roll back. Original contents are retained in payload/FrameViewer.app.");
        restart = true;
        throw std::runtime_error("Updated FrameViewer failed to start.");
    }
    std::error_code ignored;
    fs::remove_all(candidate, ignored);
    fs::remove(stage / "payload", ignored);
}
#endif

template<class Char>
int run(int argc, Char **argv) {
    if (argc != 5 || Path(argv[1]) != "--wait-pid" || Path(argv[3]) != "--target") return 2;
    const std::string text = Path(argv[2]).string();
    int pid = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), pid);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || pid <= 0) return 2;
    const Path stage = helperPath().parent_path(), target = Path(argv[4]).make_preferred();
    const auto name = stage.filename().string();
    constexpr std::string_view prefix = ".frameviewer-update-";
    if (name.size() != prefix.size() + 6 || !name.starts_with(prefix) ||
        !target.is_absolute() || !target.has_filename() || target != target.lexically_normal() ||
        fs::equivalent(target, stage) || !fs::equivalent(target.parent_path(), stage.parent_path()))
        return 2;
    bool restart = false;
    try {
#ifdef _WIN32
        require(present(stage.parent_path(), stage.filename(), true), "Invalid staging directory.");
#endif
        require(isInstallation(target), "Invalid FrameViewer installation.");
        fs::current_path(target.parent_path());
        require(waitForExit(pid), "FrameViewer is still running. No files were replaced.");
        restart = true;
#ifdef _WIN32
        require(present(stage, "payload", true), "Missing update payload.");
#else
        require(directory(stage / "payload"), "Invalid update payload.");
#endif
        install(target, stage, restart);
        report(stage / "installed", "");
        return 0;
    } catch (const std::exception &error) {
        report(stage / "update-error.txt", error.what());
        if (restart) launch(target, false);
        return 1;
    }
}
} // namespace

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) try {
    int argc;
    auto args = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!args) return 2;
    const int result = run(argc, args);
    LocalFree(args);
    return result;
} catch (...) { return 2; }
#else
int main(int argc, char **argv) try { return run(argc, argv); }
catch (...) { return 2; }
#endif
