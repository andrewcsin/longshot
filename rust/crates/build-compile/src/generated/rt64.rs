//! The lifted code's runtime, `a64.h` and `a64_rt.c`, as a64-kit's `rt/` with a 64-bit guest window (`nx2/rtgen.py`).
//!
//! a64-kit maps all guest memory below 4 GB (`A64_MEM + (uint32_t)addr`): the game's 39-bit address space does not fit.
//! With `A64_ADDR64` an access is `A64_MEM + addr` over a reservation of the whole space, and code lookups refuse
//! anything above 4 GB instead of truncating it. It also adds the interrupt flag and `A64_POLL` for the loop-header polls.
//!
//! The changes are text substitutions on the vendored files, each required to match exactly once, so a refreshed
//! a64-kit that moved these lines stops the build here instead of silently keeping the 32-bit window.

use build_core::{Error, IoContext, Result, fsx};
use std::path::Path;
const POLL_DECL: &str = r#"
/* (nx2/poll.py) loop back-edge interrupt polls: A64_POLLING builds clear c->poll and call a64_poll_cur, the backend's,
   when it is set. The call is handed nothing on purpose: the context parameter is noescape (A64_NOESC) and never
   captured, so a call with no pointer argument cannot touch *c, and the compiler keeps guest registers in host registers
   across the loop. (a64_poll(c), the old form, made every loop body reload and store them: a call that takes c may change
   any of it.) The poll sits before the backward goto, after the body's stores: at the loop header, a call C cannot mark
   as returning (LLVM's willreturn) left the stores after it not guaranteed to execute, and nothing was promoted.
   a64_poll_cur finds the thread's context itself (host/mkw_glue.c, hos_ctx). A64_POLL_CTX keeps the old form for the
   emulator-hosted DLL (nx2/rt/eden_shim.c), whose host's poll takes the context. */
void a64_poll(Ctx *A64_NOESC c);
void a64_poll_cur(void);
#if defined(A64_POLLING) && defined(A64_POLL_CTX)
#define A64_POLL(c) do { if (__builtin_expect(__atomic_load_n(&(c)->poll, __ATOMIC_RELAXED) != 0, 0)) a64_poll(c); } while (0)
#elif defined(A64_POLLING)
#define A64_POLL(c) do { if (__builtin_expect(__atomic_load_n(&(c)->poll, __ATOMIC_RELAXED) != 0, 0)) { \
    __atomic_store_n(&(c)->poll, 0, __ATOMIC_RELAXED); a64_poll_cur(); } } while (0)
#else
#define A64_POLL(c) ((void)0)
#endif"#;
const ADDR64: &str = r#"#ifndef A64_ADDR64
#define A64_ADDR64 1   /* (nx2/rtgen.py: 64-bit guest window) */
#endif
#if A64_ADDR64
#define A64_PTR(a) (A64_MEM + (uint64_t)(a))
#define A64_DIRTY_PAGES (1ull << 27)   /* (nx2/rtgen.py) A64_WRITE_TRACK: a mark per 4 KB page of the 512 GB window */
#else
#define A64_DIRTY_PAGES (1ull << 20)
#define A64_PTR(a) (A64_MEM + (uint32_t)(a))
#endif"#;
const RET_MISMATCH: &str = r#"void a64_ret_mismatch(Ctx *A64_NOESC c, uint64_t pc);         /* RET to something other than the caller (debug builds) */"#;
const THREAD: &str = r#"    void *thread;               /* the OS layer's thread object */
} GuestContext;"#;
const LOOKUP: &str = r#"    uint32_t a = (uint32_t)addr, lo = 0, hi = a64_fn_count;"#;
const MARK_NATIVE: &str = r#"extern uint8_t a64_dirty[1u << 20];
/* (Tried 2026-10-21: reading a mark first and writing it only when clear, against cache lines moving between cores:
   game threads +1.1 ms a frame, the code 18 MB bigger. Not kept.) */
#define A64_MARK(a, n) (__atomic_store_n(&a64_dirty[(uint32_t)(a) >> 12], 1, __ATOMIC_RELEASE), \
                        __atomic_store_n(&a64_dirty[(uint32_t)((a) + (n) - 1) >> 12], 1, __ATOMIC_RELEASE))"#;
const MARK_NATIVE_64: &str = r#"extern uint8_t a64_dirty[A64_DIRTY_PAGES];
/* (Tried 2026-10-21: reading a mark first and writing it only when clear, against cache lines moving between cores:
   game threads +1.1 ms a frame, the code 18 MB bigger. Not kept.) */
#define A64_DIRTY_AT(a) (((uint64_t)(a) >> 12) & (A64_DIRTY_PAGES - 1))
#if defined(A64_MARK_BITMAP)
/* (local, build.py RX_MARK_BITMAP: host/mark_bitmap.c) only a store that starts on a GPU page marks: a bit per page the host
   sets when a GPU mapping is made, and for the page before it too, so that a store crossing into a mapping from the page
   before is caught by its first byte; read-only on the store path */
extern uint8_t a64_gpu_pages[A64_DIRTY_PAGES / 8];
#define A64_GPU_PAGE(a) ((a64_gpu_pages[A64_DIRTY_AT(a) >> 3] >> (A64_DIRTY_AT(a) & 7)) & 1)
#define A64_MARK(a, n) (A64_GPU_PAGE(a) ? \
                        (void)(__atomic_store_n(&a64_dirty[A64_DIRTY_AT(a)], 1, __ATOMIC_RELEASE), \
                               __atomic_store_n(&a64_dirty[A64_DIRTY_AT((a) + (n) - 1)], 1, __ATOMIC_RELEASE)) : (void)0)
#else
#define A64_MARK(a, n) (__atomic_store_n(&a64_dirty[A64_DIRTY_AT(a)], 1, __ATOMIC_RELEASE), \
                        __atomic_store_n(&a64_dirty[A64_DIRTY_AT((a) + (n) - 1)], 1, __ATOMIC_RELEASE))
#endif"#;

/// The substitutions of each file: (old, new).
fn substitutions(name: &str) -> Vec<(String, String)> {
    match name {
        "a64.h" => vec![
            (
                THREAD.to_string(),
                THREAD.replace(
                    "\n} GuestContext;",
                    "\n    uint32_t poll;              /* (nx2/rtgen.py) interrupt request: A64_POLL clears it and calls \
                     a64_poll_cur when set */\n} GuestContext;",
                ),
            ),
            (RET_MISMATCH.to_string(), format!("{RET_MISMATCH}{POLL_DECL}")),
            ("#define A64_PTR(a) (A64_MEM + (uint32_t)(a))".to_string(), ADDR64.to_string()),
            (MARK_NATIVE.to_string(), MARK_NATIVE_64.to_string()),
        ],
        "a64_rt.c" => vec![
            (
                LOOKUP.to_string(),
                format!(
                    "#if A64_ADDR64\n    if (addr >> 32) return NULL;   /* (code lies below 4 GB: never a truncated match) */\n\
                     #endif\n{LOOKUP}"
                ),
            ),
            ("uint8_t a64_dirty[1u << 20];".to_string(), "uint8_t a64_dirty[A64_DIRTY_PAGES];".to_string()),
        ],
        _ => vec![],
    }
}

/// The two files written into `out` from a64-kit's `rt/` (`kit_rt`), each only when it changed.
pub fn write(kit_rt: &Path, out: &Path) -> Result<()> {
    for name in ["a64.h", "a64_rt.c"] {
        let src = kit_rt.join(name);
        let mut text = std::fs::read_to_string(&src).at(&src)?;
        for (old, new) in substitutions(name) {
            let n = text.matches(old.as_str()).count();
            if n != 1 {
                let head: String = old.chars().take(60).collect();
                return Err(Error::format(
                    format!("a64-kit rt/{name}"),
                    format!("{head:?} found {n} times (expected once): update build-compile's generated/rt64.rs"),
                ));
            }
            text = text.replacen(old.as_str(), &new, 1);
        }
        let head = format!(
            "/* Generated by mkw-recomp nx2/rtgen.py from a64-kit rt/{name} (64-bit guest window). Do not edit. */\n"
        );
        fsx::write_if_changed(&out.join(name), format!("{head}{text}").as_bytes())?;
    }
    Ok(())
}
