#include "rom_file.h"

#include <algorithm>
#include <fstream>
#include <string>
#ifdef _WIN32
#include <windows.h>
#else
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#endif

rom_file::Result rom_file::read(const std::filesystem::path& path, std::vector<uint8_t>& data,
                                bool* converted) {
    data.clear();
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return Result::CannotRead;
    if (file.tellg() != std::streamoff(size)) return Result::WrongSize;
    file.seekg(0);
    data.resize(size);
    if (!file.read(reinterpret_cast<char*>(data.data()), data.size())) {
        data.clear();
        return Result::CannotRead;
    }
    const uint32_t header = (uint32_t(data[0]) << 24) | (uint32_t(data[1]) << 16) |
                            (uint32_t(data[2]) << 8) | data[3];
    if (header == 0x37804012) {
        for (size_t i = 0; i < data.size(); i += 2) std::swap(data[i], data[i + 1]);
    } else if (header == 0x40123780) {
        for (size_t i = 0; i < data.size(); i += 4) {
            std::swap(data[i], data[i + 3]);
            std::swap(data[i + 1], data[i + 2]);
        }
    } else if (header != 0x80371240) {
        data.clear();
        return Result::InvalidHeader;
    }
    if (converted) *converted = header != 0x80371240;
    return Result::Good;
}

bool rom_file::store(const std::filesystem::path& path, const std::vector<uint8_t>& data) {
    if (data.size() != size) return false;
    auto temporary = path;
#ifdef _WIN32
    temporary += "." + std::to_string(GetCurrentProcessId()) + ".tmp";
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(data.data()), data.size());
    out.close();
    const bool committed = out && MoveFileExW(temporary.c_str(), path.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
#else
    // Use an exclusive, private file beside the destination. Rename only
    // after the entire copy has been written and closed successfully.
    auto pattern = path.string() + ".tmp.XXXXXX";
    const int fd = mkstemp(pattern.data());
    if (fd < 0) return false;
    temporary = pattern;
    std::FILE* file = fdopen(fd, "wb");
    bool complete = false;
    if (file) {
        const auto written = std::fwrite(data.data(), 1, data.size(), file);
        complete = std::fclose(file) == 0 && written == data.size();
    } else {
        close(fd);
    }
    const bool committed = complete && std::rename(temporary.c_str(), path.c_str()) == 0;
#endif
    if (!committed) {
        std::error_code ec;
        std::filesystem::remove(temporary, ec);
    }
    return committed;
}
