// A short-lived fake desktop app. This never starts Qt or a real user profile.
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
#ifdef _WIN32
int wmain(int argc, wchar_t **argv) {
#else
int main(int argc, char **argv) {
#endif
    if (argc != 1) return 9;
    const auto directory = fs::absolute(argv[0]).parent_path();
    std::ifstream version(directory / "FrameViewer-version.txt");
    std::string value;
    if (!(version >> value) || value == "broken") return 8;
    if (value == "new")
        std::this_thread::sleep_for(std::chrono::milliseconds(2400));
    std::ofstream(directory / "launch-record.txt") << value << '\n';
    return 0;
}
