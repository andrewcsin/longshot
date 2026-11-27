// Optional small-file persistence for stream_prediction::Model.
// Call from the model's owner or under its lock, outside a render-time budget.
#pragma once
#include "stream_prediction.h"
#include "stream_cache_file.h"
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <string>
#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#endif

namespace stream_prediction {
inline bool load_file(Model& model, const std::string& path) {
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) return false;
    if (std::fseek(file, 0, SEEK_END) != 0) { std::fclose(file); return false; }
    const long length = std::ftell(file);
    if (length < long(detail::header_bytes) || length > long(detail::max_file_bytes) ||
        std::fseek(file, 0, SEEK_SET) != 0) { std::fclose(file); return false; }
    std::vector<std::uint8_t> bytes(std::size_t(length), std::uint8_t{});
    const bool read = std::fread(bytes.data(), 1, bytes.size(), file) == bytes.size() &&
        std::fgetc(file) == EOF && !std::ferror(file);
    const bool closed = std::fclose(file) == 0;
    return read && closed && model.decode(bytes);
}

inline bool save_file_atomic(Model& model, const std::string& path) {
    const auto bytes = model.encode();
    if (bytes.size() < detail::header_bytes || bytes.size() > detail::max_file_bytes) return false;
    if (!stream_cache_file::replace(path, [&](FILE* file) {
            return std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
        })) return false;
    model.saved();
    return true;
}
} // namespace stream_prediction
