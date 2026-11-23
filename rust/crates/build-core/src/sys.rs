//! What only the system can tell or do: the memory free, what a process tree holds, keeping the PC awake, a file
//! removed when the PC restarts.
//!
//! Linux reads `/proc`; Windows calls the Win32 functions through `windows-sys`, the builder's one place with `unsafe`
//! (each call is a plain query on memory this module owns).

/// The memory available now, in bytes.
pub(crate) fn available_memory() -> Option<u64> {
    imp::available_memory()
}

/// The resident bytes of process `pid` and of the processes it started.
pub(crate) fn tree_resident(pid: u32) -> Option<u64> {
    imp::tree_resident(pid)
}

/// Keeps the PC from sleeping and this process from Windows' power throttling (EcoQoS: issue 87, a background
/// window's build at 0 % CPU) while the build runs. Nothing to do elsewhere.
pub fn stay_awake() {
    imp::stay_awake();
}

/// Windows: `path` (a file a running program holds) removed when the PC restarts. Nothing to do elsewhere (a held
/// file can be removed there).
pub(crate) fn delete_at_restart(path: &std::path::Path) {
    imp::delete_at_restart(path);
}

#[cfg(not(windows))]
mod imp {
    use std::fs;

    pub(super) fn available_memory() -> Option<u64> {
        let text = fs::read_to_string("/proc/meminfo").ok()?;
        let line = text.lines().find(|l| l.starts_with("MemAvailable:"))?;
        let kb: u64 = line.split_whitespace().nth(1)?.parse().ok()?;
        Some(kb * 1024)
    }

    pub(super) fn tree_resident(pid: u32) -> Option<u64> {
        // (statm's second field: resident pages; the page size is 4 KB on every PC the builder runs on)
        const PAGE: u64 = 4096;
        let statm = fs::read_to_string(format!("/proc/{pid}/statm")).ok()?;
        let mut bytes = statm.split_whitespace().nth(1)?.parse::<u64>().ok()? * PAGE;
        if let Ok(tasks) = fs::read_dir(format!("/proc/{pid}/task")) {
            for task in tasks.flatten() {
                let Ok(children) = fs::read_to_string(task.path().join("children")) else { continue };
                for child in children.split_whitespace().filter_map(|c| c.parse::<u32>().ok()) {
                    bytes += tree_resident(child).unwrap_or(0);
                }
            }
        }
        Some(bytes)
    }

    pub(super) fn stay_awake() {}

    pub(super) fn delete_at_restart(_path: &std::path::Path) {}
}

#[cfg(windows)]
#[allow(unsafe_code)]
mod imp {
    use windows_sys::Win32::System::Power::{ES_CONTINUOUS, ES_SYSTEM_REQUIRED, SetThreadExecutionState};
    use windows_sys::Win32::System::SystemInformation::{GlobalMemoryStatusEx, MEMORYSTATUSEX};
    use windows_sys::Win32::System::Threading::{
        GetCurrentProcess, PROCESS_POWER_THROTTLING_CURRENT_VERSION, PROCESS_POWER_THROTTLING_EXECUTION_SPEED,
        PROCESS_POWER_THROTTLING_STATE, ProcessPowerThrottling, SetProcessInformation,
    };

    pub(super) fn available_memory() -> Option<u64> {
        let mut m =
            MEMORYSTATUSEX { dwLength: std::mem::size_of::<MEMORYSTATUSEX>() as u32, ..unsafe { std::mem::zeroed() } };
        // SAFETY: `m` is a MEMORYSTATUSEX of this size, owned here, as the call requires.
        (unsafe { GlobalMemoryStatusEx(&mut m) } != 0).then_some(m.ullAvailPhys)
    }

    pub(super) fn tree_resident(_pid: u32) -> Option<u64> {
        // (not told: the gate then counts a running job's whole need as still to come, the careful side)
        None
    }

    pub(super) fn stay_awake() {
        let state = PROCESS_POWER_THROTTLING_STATE {
            Version: PROCESS_POWER_THROTTLING_CURRENT_VERSION,
            ControlMask: PROCESS_POWER_THROTTLING_EXECUTION_SPEED,
            StateMask: 0,
        };
        // SAFETY: plain calls on this process; `state` lives across the call and its size is the one given.
        unsafe {
            SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
            SetProcessInformation(
                GetCurrentProcess(),
                ProcessPowerThrottling,
                (&state as *const PROCESS_POWER_THROTTLING_STATE).cast(),
                std::mem::size_of::<PROCESS_POWER_THROTTLING_STATE>() as u32,
            );
        }
    }

    pub(super) fn delete_at_restart(path: &std::path::Path) {
        use std::os::windows::ffi::OsStrExt;
        let wide: Vec<u16> = path.as_os_str().encode_wide().chain([0]).collect();
        // SAFETY: `wide` is a NUL-terminated path that outlives the call; a null target asks for a removal.
        unsafe {
            windows_sys::Win32::Storage::FileSystem::MoveFileExW(
                wide.as_ptr(),
                std::ptr::null(),
                windows_sys::Win32::Storage::FileSystem::MOVEFILE_DELAY_UNTIL_REBOOT,
            );
        }
    }
}
