#include "gpu/vk/shot_publish.h"

#include <cassert>
#include <fstream>
#include <string>

using mkwvk::shot_publish::no_replace;
using mkwvk::shot_publish::Result;

static std::string read(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

int main(int argc, char** argv) {
    assert(argc == 2);
    const auto folder = std::filesystem::path(argv[1]);
    const auto staged = folder / "capture.part";
    const auto destination = folder / "companion.png";
    std::ofstream(staged, std::ios::binary) << "complete PNG";
    std::ofstream(destination, std::ios::binary) << "previous PNG";
    assert(no_replace(staged, destination) == Result::occupied);
    assert(read(destination) == "previous PNG");
    assert(read(staged) == "complete PNG");

    std::filesystem::remove(destination);
    assert(no_replace(staged, destination) == Result::published);
    assert(read(destination) == "complete PNG");
    if (std::filesystem::exists(staged)) std::filesystem::remove(staged);
    assert(no_replace(staged, folder / "missing.png") == Result::failed);
    assert(!std::filesystem::exists(folder / "missing.png"));
}

