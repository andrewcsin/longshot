// (longshot) RX_VK_MEM_CHECK=1: a check of the rules the memory sync rests on (vk_memory.cpp), off by default.
//
// Guest memory has several copies in the renderer (the submit-time captures, the VRAM mirrors, the write-back shadows) and
// several tables that say which copy of a page is newest. The rules that keep them agreeing are spread over the code as
// comments; this states six of them as counters. vk_memory.cpp and vk_replay.cpp call in at the places where each rule
// could break, behind one test of the switch each; nothing here changes what the renderer does, and nothing aborts. A
// rule broken is counted, its first few cases are logged with the page and where, and one line every 600 submits has the
// totals ("vk: mem check: ...").
//
// The rules, and what breaking each one means:
//   take_open, collect_open  A capture is taken, or the written pages collected, only between recordings. Both stamp
//                            CPU pages with a new generation, and a recording's end sets every pool it synced to "current
//                            as of now": a page stamped while the recording was open would be taken for synced.
//   seq_mismatch             The capture a submission takes is the one its own submit made. They are paired by their
//                            place in a queue alone: one capture made with no take, or the reverse, shifts every later
//                            pair by one and nothing else would say so.
//   sync_over_gpu            A mirror sync does not copy a capture's page over GPU words the capture cannot hold: a page
//                            the GPU wrote in a submission that was not done when the capture was made, and that the
//                            capture did not mark late (its write-back was not recorded yet, so nothing waits or fixes).
//   sync_over_gpu_only       A mirror sync does not copy the CPU's page over one the GPU wrote through a pointer (a bare
//                            or wide range): those words are in the mirror alone and are never written back.
//   live reads               Design rule 2: nothing the replay reads comes from live guest memory. Each dirty page a
//                            sync copies from guest memory as it is now is counted by why no capture had it.
//   gen                      The generation counter is 32 bits and 0 means "never written". How fast it runs says when
//                            it would wrap; a step backwards (a wrap) is counted.
//
// What it keeps: a record a page (4 KB), only for pages a capture took or the GPU wrote, and counters. Its own mutex,
// taken last and never held over a call out: any thread may call in. Pure: no Vulkan, no renderer headers.
// Tests: tests/test_mem_check.py drives it with made-up events, one sequence per rule.
#pragma once
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mem_check {

enum Kind : int {
    kTakeOpen,          // (a capture taken while a recording is open)
    kCollectOpen,       // (the written pages collected while a recording is open)
    kSeqMismatch,       // (the capture taken is not the one the submission's submit made)
    kSyncOverGpu,       // (a capture's page copied over a newer GPU write, the page not late in the capture)
    kSyncOverGpuOnly,   // (the CPU's page copied over a page the GPU wrote through a pointer)
    kGenBack,           // (the generation counter went backwards: it wrapped)
    kKinds
};
inline const char* kind_name(Kind k) {
    static const char* const names[kKinds] = {"take_open", "collect_open", "seq_mismatch", "sync_over_gpu", "sync_over_gpu_only",
                                              "gen_back"};
    return names[k];
}
// (why a dirty page was read from live guest memory at a sync)
enum Live : int {
    kLiveNeverCaptured,   // (no capture ever held the page)
    kLiveWrittenSince,    // (written again since its capture: by the collection, or by the replay itself)
    kLiveRetired,         // (its capture is the newest, but the capture's buffer was let go)
    kLiveNotCopied,       // (its capture stamped it and copied nothing: no buffer, or more than the capture copies)
    kLives
};

class Check {
public:
    using LogFn = void (*)(const char* line);
    static constexpr uint64_t kLogFirst = 8;            // (cases logged of each kind)
    static constexpr uint64_t kSummaryEvery = 600;      // (submits a summary line)
    static constexpr uint64_t kMaxRangePages = 16384;   // (a GPU write of more than 64 MB is not noted page by page)
    static constexpr size_t kMaxTracked = size_t(1) << 21;   // (records kept; past it they are dropped and counted)

    explicit Check(LogFn log = nullptr) : log_(log) {}

    // ---- captures ----
    /// A capture was made and queued (the game's thread, or the replay's for one taken at once): its number, from 1
    uint64_t capture_made() {
        std::lock_guard lk(mu_);
        return ++made_;
    }
    /// A submission takes a capture. seq: the number of the one it got, 0 when the queue was empty. expected_known: the
    /// submission said which one its submit made (expected, 0: none). recording_open: a recording is being made.
    void take(uint64_t seq, bool expected_known, uint64_t expected, bool recording_open, uint64_t value) {
        locked([&] {
            takes_++;
            if (recording_open)
                violation(kTakeOpen, "a capture (#%llu) is taken while a recording is open, for submission %llu",
                          (unsigned long long)seq, (unsigned long long)value);
            if (!expected_known) {
                unpaired_++;
            } else if (seq != expected) {
                violation(kSeqMismatch, "submission %llu took capture #%llu, its own submit made #%llu (0: none)",
                          (unsigned long long)value, (unsigned long long)seq, (unsigned long long)expected);
            }
        });
    }
    /// The pages of the capture being taken: all it stamps (pages), those it holds a copy of (copied, page numbers), the
    /// late ones (late: indices into pages), and the GPU's progress when the capture was made (done)
    void take_pages(const uint32_t* pages, size_t n, const uint32_t* copied, size_t ncopied, const uint32_t* late, size_t nlate,
                    uint64_t done) {
        locked([&] {
            for (size_t i = 0; i < n; i++) {
                PageRec& r = rec(pages[i]);
                r.flags = (r.flags & ~(kCapLate | kCapNotCopied)) | kCaptured | kCapNotCopied;
                r.cap_done = done;
            }
            for (size_t i = 0; i < ncopied; i++) rec(copied[i]).flags &= ~kCapNotCopied;
            for (size_t i = 0; i < nlate; i++)
                if (late[i] < n) rec(pages[late[i]]).flags |= kCapLate;
        });
    }
    /// The written pages are collected (once a submission, after its take)
    void collect(bool recording_open, uint64_t value) {
        locked([&] {
            if (recording_open)
                violation(kCollectOpen, "the written pages are collected while a recording is open, for submission %llu",
                          (unsigned long long)value);
        });
    }

    // ---- the GPU's writes ----
    /// The GPU writes guest pages [page0, page1] in the submission with this timeline value (a written binding, a copy)
    void gpu_wrote(uint64_t page0, uint64_t page1, uint64_t value) {
        locked([&] {
            if (page1 < page0 || page1 - page0 >= kMaxRangePages) {
                ranges_skipped_++;
                return;
            }
            for (uint64_t p = page0; p <= page1; p++) {
                PageRec& r = rec((uint32_t)p);
                if (value > r.gpu_value) r.gpu_value = value;
            }
        });
    }
    /// The GPU writes [page0, page1] through a pointer: never written back, the words are in the mirror alone
    void gpu_only(uint64_t page0, uint64_t page1) {
        locked([&] {
            if (page1 < page0 || page1 - page0 >= kMaxRangePages) {
                ranges_skipped_++;
                return;
            }
            for (uint64_t p = page0; p <= page1; p++) rec((uint32_t)p).flags |= kGpuOnly;
        });
    }

    // ---- mirror syncs ----
    /// A mirror sync copies the CPU's version of a dirty page into the mirror of the pool at pool_lo: from a capture's
    /// buffer (from_capture), or from guest memory as it is now
    void sync_page(uint64_t page, bool from_capture, uint64_t pool_lo) {
        locked([&] {
            syncs_++;
            const auto it = pages_.find((uint32_t)page);
            if (it == pages_.end()) return;
            const PageRec& r = it->second;
            if (r.flags & kGpuOnly)
                violation(kSyncOverGpuOnly, "a sync copies the CPU's page %#llx (pool %#llx, %s) over words the GPU wrote through a pointer",
                          (unsigned long long)(page << 12), (unsigned long long)pool_lo, from_capture ? "from a capture" : "live");
            if (from_capture && (r.flags & kCaptured) && !(r.flags & kCapLate) && r.gpu_value > r.cap_done)
                violation(kSyncOverGpu, "a sync copies a capture's page %#llx (pool %#llx) over the GPU's write in submission %llu: "
                          "the capture was made with the GPU at %llu and did not mark the page late",
                          (unsigned long long)(page << 12), (unsigned long long)pool_lo, (unsigned long long)r.gpu_value,
                          (unsigned long long)r.cap_done);
        });
    }
    /// The sync read the page from live guest memory. page_gen: the page's generation; entry_gen: its capture entry's (0:
    /// none); buffer_kept: that capture's buffer is still there
    void live_read(uint64_t page, uint32_t page_gen, uint32_t entry_gen, bool buffer_kept) {
        locked([&] {
            const auto it = pages_.find((uint32_t)page);
            const bool not_copied = it != pages_.end() && (it->second.flags & kCapNotCopied);
            Live why;
            if (entry_gen && entry_gen == page_gen) why = buffer_kept ? kLiveWrittenSince : kLiveRetired;
            else if (not_copied) why = kLiveNotCopied;
            else if (!entry_gen) why = kLiveNeverCaptured;
            else why = kLiveWrittenSince;
            lives_[why]++;
        });
    }

    // ---- once a submission ----
    /// A submission's memory work is done. gen_now: the generation counter; now_ns: a steady clock. Every kSummaryEvery
    /// calls the summary line is logged
    void submit(uint32_t gen_now, int64_t now_ns) {
        locked([&] {
            if (submits_ && gen_now < last_gen_)
                violation(kGenBack, "the generation counter went from %u back to %u: it wrapped, and every page now reads as older "
                          "than its pool's sync", last_gen_, gen_now);
            last_gen_ = gen_now;
            if (!submits_) sum_gen_ = gen_now, sum_ns_ = now_ns;
            if (++submits_ % kSummaryEvery == 0) pending_.push_back(summary_locked(gen_now, now_ns));
        });
    }

    // ---- what was counted (the tests, and the summary) ----
    uint64_t count(Kind k) {
        std::lock_guard lk(mu_);
        return counts_[k];
    }
    uint64_t live(Live l) {
        std::lock_guard lk(mu_);
        return lives_[l];
    }
    uint64_t violations() {
        std::lock_guard lk(mu_);
        uint64_t n = 0;
        for (uint64_t c : counts_) n += c;
        return n;
    }
    uint64_t unpaired_takes() {
        std::lock_guard lk(mu_);
        return unpaired_;
    }
    size_t tracked() {
        std::lock_guard lk(mu_);
        return pages_.size();
    }
    /// The summary line as it would be logged now
    std::string summary(uint32_t gen_now, int64_t now_ns) {
        std::lock_guard lk(mu_);
        return summary_locked(gen_now, now_ns);
    }

private:
    static constexpr uint32_t kGpuOnly = 1, kCapLate = 2, kCapNotCopied = 4, kCaptured = 8;
    struct PageRec {
        uint64_t gpu_value = 0;   // (the newest submission whose GPU work wrote the page; 0: none noted)
        uint64_t cap_done = 0;    // (the GPU's progress when the capture that last took the page was made)
        uint32_t flags = 0;
    };

    PageRec& rec(uint32_t page) {
        if (pages_.size() >= kMaxTracked && !pages_.count(page)) pages_.clear(), table_resets_++;
        return pages_[page];
    }
    // (mu_ held) one more case of a kind: counted, and its line kept for the log while it is among the first
    void violation(Kind k, const char* fmt, ...) {
        if (++counts_[k] > kLogFirst) return;
        char text[400];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(text, sizeof text, fmt, ap);
        va_end(ap);
        std::string line = std::string("vk: mem check: ") + kind_name(k) + " #" + std::to_string(counts_[k]) + ": " + text;
        if (counts_[k] == kLogFirst) line += " (the last one logged of this kind; the summary line counts on)";
        pending_.push_back(std::move(line));
    }
    std::string summary_locked(uint32_t gen_now, int64_t now_ns) {
        const uint64_t dgen = gen_now >= sum_gen_ ? gen_now - sum_gen_ : 0;
        const double seconds = (double)(now_ns - sum_ns_) / 1e9;
        const double rate = seconds > 0 ? (double)dgen / seconds : 0;   // (generations a second)
        const std::string wrap = rate > 0 ? format("wraps in %.1f h at this rate", (double)(UINT32_MAX - gen_now) / rate / 3600)
                                          : std::string("not moving");
        std::string text = format(
            "vk: mem check: %llu submits: take_open %llu, collect_open %llu, seq_mismatch %llu (%llu of %llu takes not paired), "
            "sync_over_gpu %llu, sync_over_gpu_only %llu (of %llu pages synced), gen_back %llu; live reads: %llu never captured, "
            "%llu written since their capture, %llu capture retired, %llu not copied by their capture; gen %u (+%llu, %.0f a "
            "second, %s); %llu pages tracked (%llu table resets, %llu ranges too large to note)",
            (unsigned long long)submits_, (unsigned long long)counts_[kTakeOpen], (unsigned long long)counts_[kCollectOpen],
            (unsigned long long)counts_[kSeqMismatch], (unsigned long long)unpaired_, (unsigned long long)takes_,
            (unsigned long long)counts_[kSyncOverGpu], (unsigned long long)counts_[kSyncOverGpuOnly], (unsigned long long)syncs_,
            (unsigned long long)counts_[kGenBack], (unsigned long long)lives_[kLiveNeverCaptured],
            (unsigned long long)lives_[kLiveWrittenSince], (unsigned long long)lives_[kLiveRetired],
            (unsigned long long)lives_[kLiveNotCopied], gen_now, (unsigned long long)dgen, rate, wrap.c_str(),
            (unsigned long long)pages_.size(), (unsigned long long)table_resets_, (unsigned long long)ranges_skipped_);
        sum_gen_ = gen_now, sum_ns_ = now_ns;
        return text;
    }
    // (printf into a string: through a va_list, so a long line is cut at the buffer's end and never past it)
    static std::string format(const char* fmt, ...) {
        char text[1400];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(text, sizeof text, fmt, ap);
        va_end(ap);
        return text;
    }
    // (the body under mu_; the lines it made are logged after the lock is let go: the log takes locks of its own)
    template <class F> void locked(F&& body) {
        std::vector<std::string> lines;
        {
            std::lock_guard lk(mu_);
            body();
            lines.swap(pending_);
        }
        if (log_)
            for (const std::string& line : lines) log_(line.c_str());
    }

    std::mutex mu_;
    LogFn log_;
    std::unordered_map<uint32_t, PageRec> pages_;
    std::vector<std::string> pending_;
    uint64_t counts_[kKinds] = {};
    uint64_t lives_[kLives] = {};
    uint64_t made_ = 0, takes_ = 0, unpaired_ = 0, syncs_ = 0, submits_ = 0, table_resets_ = 0, ranges_skipped_ = 0;
    uint32_t last_gen_ = 0, sum_gen_ = 0;
    int64_t sum_ns_ = 0;
};

} // namespace mem_check
