// (longshot) The console's way to the registry: a line goes to the host (MkwVkHost.console_run), its answer comes back into the
// console's output, a request that waits for Link's update (a ticket) is asked about each frame until it has an answer, the lines
// the other doors ran (the live file, the bridge) are mirrored into the output, and completion asks the host for the names it
// knows. Header only and plain C++ over a table of function pointers, so tests/console_pump_test.cpp drives it with a fake host.
// Everything runs on the presenting thread; none of the host's calls waits.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "console_ui.h"

namespace mkwvk::console_pump {

/// The host's calls (the console_* members of MkwVkHost, gpu/vk/vk_api.h version 35)
struct Host {
    int (*run)(const char* line, int debug_tools, int* ticket, char* text, int cap) = nullptr;
    int (*result)(int ticket, char* text, int cap) = nullptr;
    int (*name)(int kind, int index, char* out, int cap) = nullptr;
    int (*feed)(unsigned* seq, char* out, int cap) = nullptr;
    unsigned (*room)() = nullptr;
};

constexpr int kReplyBytes = CON_TEXT_MAX;   // (the registry's reply: its text's size)
constexpr int kTicketsMax = 16;             // (requests followed at once; the host holds 32)
constexpr int kFeedPerPoll = 8;             // (other doors' lines taken in one frame)

class Pump {
public:
    Pump(console_ui::Console& con, const Host& host) : con_(con), host_(host) {
        con_.data.ctx = this;
        con_.data.name = &Pump::name_of;
    }

    /// A line from the console's "]": run by the registry's console door (which needs Debug tools: the host refuses without it),
    /// its answer printed; a pending one is followed by its ticket
    void run(const std::string& line, bool debug_tools, int64_t now_ms) {
        if (!host_.run) {
            con_.reply(CS_UNAVAILABLE, "the host has no console", now_ms);
            return;
        }
        std::vector<char> text((size_t)kReplyBytes);
        int ticket = 0;
        const ConStatus st = (ConStatus)host_.run(line.c_str(), debug_tools ? 1 : 0, &ticket, text.data(), kReplyBytes);
        con_.reply(st, text.data(), now_ms);
        if (st == CS_PENDING && ticket > 0) {
            if ((int)tickets_.size() >= kTicketsMax) tickets_.erase(tickets_.begin());
            tickets_.push_back(ticket);
        }
    }

    /// Once a frame while the console is on: the answers of the requests that were waiting (each printed once, as a new line: the
    /// output only appends), the other doors' lines, the room
    void poll(int64_t now_ms) {
        if (host_.room) con_.room = host_.room();
        for (size_t i = 0; i < tickets_.size() && host_.result;) {
            std::vector<char> text((size_t)kReplyBytes);
            const ConStatus st = (ConStatus)host_.result(tickets_[i], text.data(), kReplyBytes);
            if (st == CS_PENDING) {
                i++;
                continue;
            }
            con_.reply(st, text.data(), now_ms);
            tickets_.erase(tickets_.begin() + (long)i);
        }
        char line[512];
        for (int n = 0; host_.feed && n < kFeedPerPoll && host_.feed(&seq_, line, sizeof line); n++) con_.other_door(line, now_ms);
    }

    /// Debug tools is off: nothing is mirrored or followed while it is, and what comes on again starts from then (the other doors'
    /// lines from that moment, none of the requests that were waiting)
    void resync() { seq_ = 0, tickets_.clear(); }
    /// Requests being followed
    size_t waiting() const { return tickets_.size(); }

private:
    static int name_of(void* ctx, int kind, int index, char* out, size_t cap) {
        Pump* p = static_cast<Pump*>(ctx);
        return p->host_.name ? p->host_.name(kind, index, out, (int)cap) : 0;
    }
    console_ui::Console& con_;
    Host host_;
    std::vector<int> tickets_;
    unsigned seq_ = 0;
};

} // namespace mkwvk::console_pump
