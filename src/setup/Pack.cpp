// setup_pack: build-host tool of AeroTubeSetup.exe (src/setup/CMakeLists.txt runs it).
//   setup_pack payload <out.bin> <version> <lzms|xpress-huff|xpress|mszip> <name>=<file>...
//       the app's payload (setup/Payload.h); the first file must be an exe whose ProductVersion is <version>
// Outputs are written every run (the build tool compares their times with the inputs').
#include "setup/Payload.h"

#include "core/Utf.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#pragma comment(lib, "version.lib")

namespace fs = std::filesystem;
using namespace st::setup;

namespace {

std::string readAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

bool writeIfChanged(const fs::path& p, const std::string& data) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
    f.close();
    if (f.fail()) throw std::runtime_error("cannot write " + st::toUtf8(p.wstring()));
    return true;
}

std::string productVersion(const fs::path& exe) {
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &ignored);
    if (!size) return {};
    std::vector<std::byte> data(size);
    if (!GetFileVersionInfoW(exe.c_str(), 0, size, data.data())) return {};
    for (const wchar_t* q : {L"\\StringFileInfo\\040904b0\\ProductVersion", L"\\StringFileInfo\\040904B0\\ProductVersion"}) {
        wchar_t* value = nullptr;
        UINT len = 0;
        if (VerQueryValueW(data.data(), q, reinterpret_cast<void**>(&value), &len) && value && len > 0)
            return st::toUtf8(std::wstring_view(value, wcsnlen(value, len)));
    }
    return {};
}

int runPayload(int argc, wchar_t** argv) {
    const fs::path out = argv[2];
    const std::string version = st::toUtf8(argv[3]);
    const std::wstring algo = argv[4];
    const uint32_t algorithm = algo == L"lzms"          ? payload::kLzms
                               : algo == L"xpress-huff" ? payload::kXpressHuff
                               : algo == L"xpress"      ? payload::kXpress
                               : algo == L"mszip"       ? payload::kMszip
                                                        : 0;
    if (!algorithm) throw std::runtime_error("unknown algorithm");
    std::vector<std::pair<std::string, fs::path>> files;
    for (int i = 5; i < argc; ++i) {
        const std::wstring a = argv[i];
        const size_t eq = a.find(L'=');
        if (eq == std::wstring::npos) throw std::runtime_error("expected <name>=<file>");
        files.emplace_back(st::toUtf8(a.substr(0, eq)), fs::path(a.substr(eq + 1)));
    }
    if (files.empty()) throw std::runtime_error("no files");
    // The setup checks the exe against this version before installing: a mismatch here is a build error.
    if (const std::string v = productVersion(files[0].second); v != version)
        throw std::runtime_error("ProductVersion of " + files[0].first + " is \"" + v + "\", expected \"" + version + "\"");
    const auto t0 = std::chrono::steady_clock::now();
    const std::string data = payload::pack(version, files, algorithm);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    const payload::Info info = payload::read(data);   // what the setup will do first
    writeIfChanged(out, data);
    std::printf("setup_pack: %zu files, %llu -> %zu bytes (%s, %lld ms)\n", info.files.size(),
                static_cast<unsigned long long>(info.totalSize), data.size(), st::toUtf8(algo).c_str(), static_cast<long long>(ms));
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc >= 6 && std::wstring_view(argv[1]) == L"payload") return runPayload(argc, argv);
        std::fprintf(stderr, "usage: setup_pack payload <out> <version> <algorithm> <name>=<file>...\n");
        return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "setup_pack: %s\n", e.what());
        return 1;
    }
}
