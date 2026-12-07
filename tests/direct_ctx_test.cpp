// tests/test_direct_ctx.py's cases: gpu/vk/vk_direct_ctx.h's contexts (DirectCtx and its StreamCtx), the binding (CtxBind),
// the objects TLS_OBJECT and STREAM_OBJECT make in them, and the grace epoch, compiled with gpu/vk/vk_direct_ctx.cpp alone.
// One case a run: a thread's own context lives as long as the thread, so each case starts from a fresh process.
#include "vk_direct_ctx.h"

#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

namespace mkwvk {
void logf(const char* fmt, ...) {   // (vk_main.cpp's: the line a slot past kCtxSlots writes)
    va_list args;
    va_start(args, fmt);
    std::vprintf(fmt, args);
    va_end(args);
}
} // namespace mkwvk

namespace {
using namespace mkwvk;

std::atomic<int> made{0}, gone{0};
struct Counted {
    int value = 0;
    Counted() { made++; }
    ~Counted() { gone++; }
};
TLS_OBJECT(obj, Counted)
STREAM_OBJECT(sobj, Counted)

const char* running = "";
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s: %s (made %d, destroyed %d)\n", running, what, made.load(), gone.load());
    std::exit(1);
}

// (two threads at once: each waits here until both arrived)
struct Meet {
    std::mutex mu;
    std::condition_variable cv;
    int arrived = 0;
    void arrive(int of) {
        std::unique_lock lk(mu);
        if (++arrived == of) cv.notify_all();
        cv.wait(lk, [&] { return arrived >= of; });
    }
};

void thread_contexts_apart() {
    std::mutex replay_mu;   // (the replay's lock: the replay stream's objects are used under it, as its globals were)
    Meet meet;
    Counted* own[2]{};
    Counted* streamed[2]{};
    StreamCtx* streams[2]{};
    DirectCtx* ctxs[2]{};
    auto run = [&](int i) {
        own[i] = &obj();
        {
            std::lock_guard lk(replay_mu);
            streamed[i] = &sobj();
        }
        streams[i] = &stream();
        ctxs[i] = &ctx();
        meet.arrive(2);   // (both objects alive while the other thread makes its own)
    };
    std::thread a(run, 0), b(run, 1);
    a.join(), b.join();
    check(own[0] && own[1] && own[0] != own[1], "two threads with no binding share obj()");
    check(ctxs[0] != ctxs[1] && ctxs[0]->kind == CtxKind::Thread && ctxs[1]->kind == CtxKind::Thread,
          "two threads' own contexts are not two Thread contexts");
    check(streams[0] == &replay_stream() && streams[1] == &replay_stream(), "a thread's own context's stream is not the replay's");
    check(streamed[0] == streamed[1], "two threads' own contexts do not share the replay stream's sobj()");
    check(made == 3 && gone == 2, "the threads' objects were not destroyed with them, or the replay stream's was");
}

void bind_nests() {
    Counted* own = &obj();
    DirectCtx& mine = ctx();
    check(mine.kind == CtxKind::Thread && &mine == &ctx_of_thread(), "an unbound thread's ctx() is not its own");
    check(&stream() == &replay_stream(), "an unbound thread's stream() is not the replay's");
    DirectCtx* a = ctx_new();
    DirectCtx* b = ctx_new();
    check(a->kind == CtxKind::Direct && b->kind == CtxKind::Direct, "ctx_new made no Direct context");
    check(a->stream && b->stream && a->stream != b->stream && a->stream != &replay_stream() && b->stream != &replay_stream(),
          "a Direct context has no stream of its own");
    Counted* in_a = nullptr;
    {
        CtxBind bind_a(*a);
        check(&ctx() == a, "CtxBind(a): ctx() is not a");
        in_a = &obj();
        check(in_a != own && a->slots[obj_slot] == in_a, "CtxBind(a): obj() is not a's");
        check(&stream() == a->stream, "CtxBind(a): stream() is not a's own");
        Counted* streamed_a = &sobj();
        check(a->stream->slots[sobj_slot] == streamed_a, "CtxBind(a): sobj() is not in a's stream");
        {
            CtxBind bind_b(*b);
            check(&ctx() == b, "a nested CtxBind(b): ctx() is not b");
            Counted* in_b = &obj();
            check(in_b != in_a && in_b != own && b->slots[obj_slot] == in_b, "a nested CtxBind(b): obj() is not b's");
            check(&stream() == b->stream && &sobj() != streamed_a, "a nested CtxBind(b): stream() is not b's own");
        }
        check(&ctx() == a && &obj() == in_a && &stream() == a->stream && &sobj() == streamed_a,
              "after the nested binding's scope: not a's again");
    }
    check(&ctx() == &mine && &obj() == own && &stream() == &replay_stream(), "after the binding's scope: not the thread's own");
    ctx_free(b);
    ctx_free(a);
    check(made == 5 && gone == 4, "ctx_free did not destroy the Direct contexts' objects");
}

void direct_free_deletes_once() {
    DirectCtx* a = ctx_new();
    {
        CtxBind bind(*a);
        Counted* first = &obj();
        Counted* streamed = &sobj();
        check(&obj() == first && &sobj() == streamed, "a second use made the object again");
    }
    check(made == 2 && gone == 0, "a's objects destroyed before ctx_free");
    ctx_free(a);
    check(gone == 2, "ctx_free(a) did not destroy a's object and its stream's, each once");
    std::thread t([] { obj().value = 1; });
    t.join();
    check(made == 3 && gone == 3, "a joined thread's own object was not destroyed exactly once");
}

void grace_waits_for_op() {
    DirectCtx* a = ctx_new();
    uint64_t e = 0;
    {
        CtxOp op(*a);
        e = ctx_epoch_advance();
        check(!ctx_all_past(e), "a retirement's epoch passed while an op begun before it runs");
        {
            CtxOp inner(*a);   // (an op inside an op: the outer one still holds the epoch after it)
        }
        check(!ctx_all_past(e), "an op inside an op let the outer op's epoch go");
    }
    check(ctx_all_past(e), "the op ended and the epoch did not pass");
    {
        CtxOp op(*a);
        check(ctx_all_past(e), "an op begun after the retirement holds its epoch");
    }
    // (another thread's op: the retiring thread sees it begin and end)
    std::mutex mu;
    std::condition_variable cv;
    int step = 0;
    std::thread t([&] {
        CtxOp op(*a);
        std::unique_lock lk(mu);
        step = 1;
        cv.notify_all();
        cv.wait(lk, [&] { return step == 2; });
    });
    {
        std::unique_lock lk(mu);
        cv.wait(lk, [&] { return step == 1; });
    }
    const uint64_t e2 = ctx_epoch_advance();
    check(e2 > e, "a later retirement's epoch is not later");
    check(!ctx_all_past(e2), "another thread's op begun before the retirement does not hold its epoch");
    {
        std::lock_guard lk(mu);
        step = 2;
    }
    cv.notify_all();
    t.join();
    check(ctx_all_past(e2), "another thread's op ended and the epoch did not pass");
    {
        CtxOp op(ctx_of_thread());   // (the replay's: a thread's own context never holds an epoch)
        check(ctx_all_past(ctx_epoch_advance()), "a thread's own context's op holds an epoch");
    }
    ctx_free(a);
}

void thread_exit_keeps_bound_direct_ctx() {
    DirectCtx* a = ctx_new();
    Counted* own = nullptr;
    Counted* in_a = nullptr;
    std::thread t([&] {
        own = &obj();
        t_ctx = a;   // (bound, and the thread ends with it bound)
        in_a = &obj();
    });
    t.join();
    check(own && in_a && own != in_a, "the thread's obj() did not follow its binding");
    check(made == 2 && gone == 1, "the thread's end did not destroy its own object only");
    check(a->slots[obj_slot] == in_a, "the thread's end emptied the Direct context it had bound");
    ctx_free(a);
    check(gone == 2, "ctx_free did not destroy the object the ended thread made in it");
}

void list_pin_blocks_until_completed_or_discard() {
    CtxListPin* pin1 = ctx_list_pin_begin();
    const uint64_t e1 = ctx_epoch_advance();
    check(!ctx_all_past(e1), "list pin holds epoch before submit");
    ctx_list_pin_submit(pin1, 10);
    ctx_timeline_completed(9);
    check(!ctx_all_past(e1), "list pin holds epoch while timeline < retire_value");
    ctx_timeline_completed(10);
    check(ctx_all_past(e1), "list pin releases epoch once timeline >= retire_value");

    CtxListPin* pin2 = ctx_list_pin_begin();
    const uint64_t e2 = ctx_epoch_advance();
    check(!ctx_all_past(e2), "second list pin holds new epoch");
    ctx_list_pin_discard(pin2);
    check(ctx_all_past(e2), "discarded list pin releases epoch immediately");
}

struct Case {
    const char* name;
    void (*run)();
};
const Case kCases[] = {{"thread_contexts_apart", thread_contexts_apart}, {"bind_nests", bind_nests},
                       {"direct_free_deletes_once", direct_free_deletes_once}, {"grace_waits_for_op", grace_waits_for_op},
                       {"thread_exit_keeps_bound_direct_ctx", thread_exit_keeps_bound_direct_ctx},
                       {"list_pin_blocks_until_completed_or_discard", list_pin_blocks_until_completed_or_discard}};
} // namespace

int main(int argc, char** argv) {
    for (const Case& c : kCases) {
        if (argc != 2 || std::strcmp(argv[1], c.name) != 0) continue;
        running = c.name;
        c.run();
        std::printf("PASS: %s\n", c.name);
        return 0;
    }
    std::printf("FAIL: unknown case %s\n", argc == 2 ? argv[1] : "(none)");
    return 2;
}
