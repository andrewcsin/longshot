// Publish only a complete cache file. Shared by the view, arrival and portal histories.
#pragma once
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <string>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace stream_cache_file {
inline std::atomic<uint64_t> sequence{0};

template <class Write> bool replace(const std::string &path, Write write) {
#if defined(_WIN32)
    const auto pid = GetCurrentProcessId();
#else
    const auto pid = ::getpid();
#endif
    std::string temporary;
    std::FILE *file = nullptr;
    for (unsigned attempt = 0; attempt < 4 && !file; ++attempt) {
        temporary = path + ".next." + std::to_string(pid) + "." +
                    std::to_string(sequence.fetch_add(1, std::memory_order_relaxed));
        file = std::fopen(temporary.c_str(), "wbx");
        if (!file && errno != EEXIST)
            return false;
    }
    if (!file)
        return false;
    bool ok = write(file) && std::fflush(file) == 0;
#if !defined(_WIN32)
    if (ok)
        ok = ::fsync(::fileno(file)) == 0;
#endif
    if (std::fclose(file) != 0)
        ok = false;
#if defined(_WIN32)
    if (ok)
        ok = MoveFileExA(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    if (ok)
        ok = std::rename(temporary.c_str(), path.c_str()) == 0;
#endif
    if (!ok)
        std::remove(temporary.c_str());
    return ok;
}
} // namespace stream_cache_file
