//! F6 compute regions (`0x80660320`) and pass callee (`0x800672e0` water sim and 11 compute passes)
//! callback wiring onto the list-gated `compute::helpers::call` engine API.

use game_sites::{SiteCx, SiteFn};

use super::helpers;
use crate::objects;

/// List-gated `nvnCommandBufferSetRecordingMode` handler (`f_80295060` in Site 32).
///
/// Engine command lists do not mirror NVN's recording-mode toggle; return `1` on engine lists to skip
/// the NVN `blr`, and `0` on native NVN command buffers so recording proceeds unmodified.
pub fn on_set_recording_mode(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let cb = g.x(0);
    if objects::list_of(g, cb).is_some() { 1 } else { 0 }
}

/// All 156 F6 compute-region and pass-callee `at = "jump"` hooks.
pub const SITES: &[(&str, SiteFn)] = &[
    ("compute.f6.a660320.s0", helpers::call::event_wait),
    ("compute.f6.a660320.s1", helpers::call::event_signal),
    ("compute.f6.a660320.s2", helpers::call::event_wait),
    ("compute.f6.a660320.s3", helpers::call::event_wait),
    ("compute.f6.a660320.s4", helpers::call::event_wait),
    ("compute.f6.a660320.s5", helpers::call::event_signal),
    ("compute.f6.a660320.s6", helpers::call::event_wait),
    ("compute.f6.a660320.s7", helpers::call::event_signal),
    ("compute.f6.a660320.s8", helpers::call::event_wait),
    ("compute.f6.a660320.s9", helpers::call::event_wait),
    ("compute.f6.a660320.s10", helpers::call::event_signal),
    ("compute.f6.a0672e0.s0", helpers::call::bind_program),
    ("compute.f6.a0672e0.s1", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s2", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s3", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s4", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s5", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s6", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s7", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s8", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s9", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s10", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s11", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s12", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s13", helpers::call::dispatch_compute),
    ("compute.f6.a0672e0.s14", helpers::call::barrier),
    ("compute.f6.a0672e0.s15", helpers::call::barrier),
    ("compute.f6.a0672e0.s16", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s17", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s18", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s19", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s20", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s21", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s22", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s23", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s24", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s25", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s26", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s27", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s28", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s29", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s30", helpers::call::dispatch_compute),
    ("compute.f6.a0672e0.s31", helpers::call::barrier),
    ("compute.f6.a0672e0.s32", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s33", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s34", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s35", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s36", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s37", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s38", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s39", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s40", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s41", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s42", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s43", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s44", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s45", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s46", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s47", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s48", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s49", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s50", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s51", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s52", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s53", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s54", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s55", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s56", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s57", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s58", helpers::call::bind_texture),
    ("compute.f6.a0672e0.s59", helpers::call::dispatch_compute),
    ("compute.f6.a0672e0.s60", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s61", helpers::call::bind_uniform_buffer),
    ("compute.f6.a0672e0.s62", helpers::call::bind_uniform_buffer),
    ("compute.f6.a295060.s0", helpers::call::event_wait),
    ("compute.f6.a295060.s1", on_set_recording_mode),
    ("compute.f6.a295060.s2", on_set_recording_mode),
    ("compute.f6.a2952b0.s0", helpers::call::dispatch_compute),
    ("compute.f6.a364080.s0", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s0", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s1", helpers::call::barrier),
    ("compute.f6.a2adf20.s2", helpers::call::barrier),
    ("compute.f6.a2adf20.s3", helpers::call::barrier),
    ("compute.f6.a2adf20.s4", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s5", helpers::call::barrier),
    ("compute.f6.a2adf20.s6", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s7", helpers::call::barrier),
    ("compute.f6.a2adf20.s8", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s9", helpers::call::barrier),
    ("compute.f6.a2adf20.s10", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s11", helpers::call::barrier),
    ("compute.f6.a2adf20.s12", helpers::call::barrier),
    ("compute.f6.a2adf20.s13", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s14", helpers::call::barrier),
    ("compute.f6.a2adf20.s15", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s16", helpers::call::barrier),
    ("compute.f6.a2adf20.s17", helpers::call::barrier),
    ("compute.f6.a2adf20.s18", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s19", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s20", helpers::call::barrier),
    ("compute.f6.a2adf20.s21", helpers::call::barrier),
    ("compute.f6.a2adf20.s22", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s23", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s24", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s25", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s26", helpers::call::dispatch_compute),
    ("compute.f6.a2adf20.s27", helpers::call::dispatch_compute),
    ("compute.f6.a65e9a0.s0", helpers::call::dispatch_compute),
    ("compute.f6.a2a0590.s0", helpers::call::dispatch_compute),
    ("compute.f6.a2a0590.s1", helpers::call::barrier),
    ("compute.f6.a2a0590.s2", helpers::call::dispatch_compute),
    ("compute.f6.a2a0590.s3", helpers::call::barrier),
    ("compute.f6.a2a0590.s4", helpers::call::dispatch_compute),
    ("compute.f6.a2a0590.s5", helpers::call::barrier),
    ("compute.f6.a2a0590.s6", helpers::call::dispatch_compute),
    ("compute.f6.a2a0590.s7", helpers::call::dispatch_compute),
    ("compute.f6.a2a0590.s8", helpers::call::dispatch_compute),
    ("compute.f6.a2b22a0.s0", helpers::call::dispatch_compute),
    ("compute.f6.a2b22a0.s1", helpers::call::barrier),
    ("compute.f6.a2b22a0.s2", helpers::call::barrier),
    ("compute.f6.a2b22a0.s3", helpers::call::dispatch_compute),
    ("compute.f6.a2b22a0.s4", helpers::call::barrier),
    ("compute.f6.a2b22a0.s5", helpers::call::dispatch_compute),
    ("compute.f6.a2b22a0.s6", helpers::call::barrier),
    ("compute.f6.a2b22a0.s7", helpers::call::barrier),
    ("compute.f6.a2b22a0.s8", helpers::call::barrier),
    ("compute.f6.a2b22a0.s9", helpers::call::dispatch_compute),
    ("compute.f6.a2b22a0.s10", helpers::call::barrier),
    ("compute.f6.a2b22a0.s11", helpers::call::barrier),
    ("compute.f6.a2b69c0.s0", helpers::call::dispatch_compute),
    ("compute.f6.a294720.s0", helpers::call::dispatch_compute),
    ("compute.f6.a293f10.s0", helpers::call::dispatch_compute),
    ("compute.f6.a658660.s0", helpers::call::dispatch_compute),
    ("compute.f6.a658660.s1", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s2", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s3", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s4", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s5", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s6", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s7", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s8", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s9", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s10", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s11", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s12", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s13", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s14", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s15", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s16", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s17", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s18", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s19", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s20", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s21", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s22", helpers::call::bind_uniform_buffer),
    ("compute.f6.a658660.s23", helpers::call::bind_uniform_buffer),
];

#[cfg(test)]
mod tests {
    use std::ptr;

    use guest::GuestCtx;
    use host_sys::fake;
    use host_sys::gfx_engine::{MKWVK_ENG_TEXTURE, MKWVK_ENG_UNIFORM, MkwVkEngEvent, MkwVkEngListDesc, MkwVkEngRange};

    use super::*;
    use crate::compute::helpers::call;
    use crate::engine::Backend;
    use crate::layout::compute_f6::{self, EXPECTED_COUNTS};
    use crate::mem;
    use crate::trace::{Call, Trace};

    const BASE: u64 = 0x8d00_0000;
    const CMD: u64 = BASE;
    const EVENT: u64 = BASE + 0x400;
    const PROGRAM: u64 = BASE + 0x800;

    fn setup_world() -> (std::sync::MutexGuard<'static, ()>, Trace, crate::engine::ListId) {
        let guard = objects::test_lock();
        fake::reset();
        objects::reset_for_test();
        fake::map(BASE, 0x1000);
        assert!(mem::write(CMD, 0x10, 0u8));
        let t = Trace::new();
        let l = t.list_begin(&MkwVkEngListDesc::default());
        (guard, t, l)
    }

    fn gate_set_recording_mode(g: &GuestCtx<'_>) -> i32 {
        if objects::list_of(g, g.x(0)).is_some() { 1 } else { 0 }
    }

    #[test]
    fn gate_leaves_nvn_lists() {
        let (_g, t, _l) = setup_world();
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = CMD;
        assert_eq!(gate_set_recording_mode(&GuestCtx::new(&mut raw)), 0);
        assert_eq!(call::dispatch_compute_on(&mut GuestCtx::new(&mut raw), &t), 0);
        assert_eq!(call::bind_program_on(&mut GuestCtx::new(&mut raw), &t), 0);
        assert_eq!(call::bind_uniform_buffer_on(&mut GuestCtx::new(&mut raw), &t), 0);
        assert_eq!(call::bind_texture_on(&mut GuestCtx::new(&mut raw), &t), 0);
        assert_eq!(call::barrier_on(&mut GuestCtx::new(&mut raw), &t), 0);
        assert_eq!(call::event_signal_on(&mut GuestCtx::new(&mut raw), &t), 0);
        assert_eq!(call::event_wait_on(&mut GuestCtx::new(&mut raw), &t), 0);
        assert_eq!(t.calls().len(), 1); // only list_begin from setup_world
    }

    #[test]
    fn gate_routes_engine_lists_for_all_f6_dispatchers() {
        let (_g, t, l) = setup_world();
        objects::mark_list(&mut GuestCtx::new(&mut guest::Ctx::zeroed()), CMD, l);

        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = CMD;
        raw.x[1] = 1;
        assert_eq!(gate_set_recording_mode(&GuestCtx::new(&mut raw)), 1);

        raw.x[1] = PROGRAM;
        raw.x[2] = 0x20;
        assert_eq!(call::bind_program_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 5;
        raw.x[2] = 3;
        raw.x[3] = 0x2000_0000;
        raw.x[4] = 0x80;
        assert_eq!(call::bind_uniform_buffer_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 5;
        raw.x[2] = 7;
        raw.x[3] = 0xbeef_0001;
        assert_eq!(call::bind_texture_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 4;
        raw.x[2] = 5;
        raw.x[3] = 6;
        assert_eq!(call::dispatch_compute_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 0x101;
        assert_eq!(call::barrier_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = EVENT;
        raw.x[2] = 1;
        raw.x[5] = 42;
        assert_eq!(call::event_signal_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = EVENT;
        raw.x[2] = 2;
        raw.x[3] = 43;
        assert_eq!(call::event_wait_on(&mut GuestCtx::new(&mut raw), &t), 1);

        let calls = t.calls();
        assert!(calls.contains(&Call::BindProgram { list: l, program_object: PROGRAM, stages: 0x20 }));
        assert!(calls.contains(&Call::BindBuffers {
            list: l,
            kind: MKWVK_ENG_UNIFORM,
            stage: 5,
            first: 3,
            ranges: vec![MkwVkEngRange { address: 0x2000_0000, size: 0x80 }],
        }));
        assert!(calls.contains(&Call::BindHandles {
            list: l,
            kind: MKWVK_ENG_TEXTURE,
            stage: 5,
            first: 7,
            handles: vec![0xbeef_0001],
        }));
        assert!(calls.contains(&Call::Dispatch { list: l, x: 4, y: 5, z: 6 }));
        assert!(calls.contains(&Call::Barrier { list: l, flags: 0x101 }));
        assert!(calls.contains(&Call::EventSignal {
            list: l,
            event: MkwVkEngEvent { address: EVENT, value: 42, mode: 1 },
        }));
        assert!(calls.contains(&Call::EventWait {
            list: l,
            event: MkwVkEngEvent { address: EVENT, value: 43, mode: 2 },
        }));
    }

    fn expected_handler(proc_name: &str) -> SiteFn {
        match proc_name {
            "nvnCommandBufferBindProgram" => helpers::call::bind_program,
            "nvnCommandBufferBindUniformBuffer" => helpers::call::bind_uniform_buffer,
            "nvnCommandBufferBindTexture" => helpers::call::bind_texture,
            "nvnCommandBufferDispatchCompute" => helpers::call::dispatch_compute,
            "nvnCommandBufferBarrier" => helpers::call::barrier,
            "nvnCommandBufferSignalEvent" => helpers::call::event_signal,
            "nvnCommandBufferWaitEvent" => helpers::call::event_wait,
            "nvnCommandBufferSetRecordingMode" => on_set_recording_mode,
            other => panic!("unexpected proc {other}"),
        }
    }

    #[test]
    fn f6_sites_match_layout_and_wiring() {
        assert_eq!(SITES.len(), compute_f6::SITES.len());
        let expected_total: usize = EXPECTED_COUNTS.iter().map(|&(_, c)| c).sum();
        assert_eq!(SITES.len(), expected_total);

        for &(fn_addr, count) in EXPECTED_COUNTS {
            let actual = compute_f6::SITES.iter().filter(|m| m.fn_addr == fn_addr).count();
            assert_eq!(actual, count, "site count mismatch for 0x{fn_addr:08x}");
        }

        for (&(name, f), meta) in SITES.iter().zip(compute_f6::SITES.iter()) {
            assert_eq!(name, meta.name);
            assert_eq!(meta.to, meta.offset + 4, "bad to on {name}");
            if meta.fn_addr == 0x8006_72e0 {
                assert_eq!(meta.within, Some(compute_f6::WATER_ANCHOR_SITE));
                assert!(meta.sig_pattern.is_none());
            }
            assert!(ptr::fn_addr_eq(f, expected_handler(meta.proc_name)), "handler mismatch for {name}");
            assert!(
                crate::compute::SITES.iter().any(|&(s, g)| s == name && ptr::fn_addr_eq(g, f)),
                "site {name} missing or mismatched in compute::SITES"
            );
        }

        assert!(!crate::parts::GROUPS.contains(&"compute"));
    }
}
