#include "stream_portals.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
using namespace mkwvk::stream_portals;
int main(int argc, char **argv) {
    assert(argc == 2);
    Book b;
    double t = 0;
    auto pose = [&](uint64_t map, float x) {
        t += .25;
        return b.observe_pose({map, t, x, 1, 0});
    };
    for (int lap = 0; lap < 2; lap++) {
        for (int x = 0; x <= 12; x++)
            pose(1, float(x));
        assert(pose(2, 40));
        b.observe_asset(77, 250000, t);
        for (int x = 41; x <= 48; x++)
            pose(2, float(x));
        assert(pose(1, 0));
    }
    for (int x = 1; x <= 7; x++)
        pose(1, float(x));
    const Edge *next = b.next();
    assert(next && next->to == 2 && next->assets[0].sig == 77 && next->visits == 2);
    for (int x = 6; x >= 0; x--)
        pose(1, float(x));
    assert(!b.next());
    std::string path = argv[1];
    assert(b.save(path));
    Book fresh;
    assert(fresh.load(path) && fresh.size() == 2);
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << "bad";
    }
    assert(!fresh.load(path) && fresh.size() == 2);
    Book stationary;
    stationary.observe_pose({1, 0, 0, 1, 0});
    stationary.observe_pose({1, 1, 0, 1, 0});
    assert(!stationary.observe_pose({2, 2, 90, 1, 0}) && stationary.size() == 0);
    std::filesystem::remove(path);
    std::cout << "PASS approach, direction reversal, two visits, persisted hints, corrupt-file preservation and "
                 "stationary map change\n";
}
