//! What only the system can tell or do: the memory free, what a process tree holds, keeping the PC awake, a file
//! removed when the PC restarts, the registry.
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

/// A key of the registry's HKEY_LOCAL_MACHINE (`path`, its parts split by `\\`): its values, each a name and its text
/// (a string's, a list's lines joined by `\n`, a number's digits, "" for another kind), and its subkeys' names.
/// Nothing where there is no registry or the key can't be read.
pub fn machine_registry(path: &str) -> (Vec<(String, String)>, Vec<String>) {
    imp::machine_registry(path)
}

#[cfg(not(windows))]
mod imp {
    pub(super) fn machine_registry(_path: &str) -> (Vec<(String, String)>, Vec<String>) {
        (Vec::new(), Vec::new())
    }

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
    use windows_sys::Win32::System::Registry::{
        HKEY, HKEY_LOCAL_MACHINE, KEY_READ, REG_DWORD, REG_EXPAND_SZ, REG_MULTI_SZ, REG_SZ, RegCloseKey, RegEnumKeyExW,
        RegEnumValueW, RegOpenKeyExW,
    };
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

    /// UTF-16 up to its first NUL, as text.
    fn text(w: &[u16]) -> String {
        String::from_utf16_lossy(&w[..w.iter().position(|&c| c == 0).unwrap_or(w.len())])
    }

    pub(super) fn machine_registry(path: &str) -> (Vec<(String, String)>, Vec<String>) {
        let wide: Vec<u16> = path.encode_utf16().chain([0]).collect();
        let mut key: HKEY = std::ptr::null_mut();
        // SAFETY: `wide` is NUL-ended and lives across the call; `key` is written by it, and closed below.
        if unsafe { RegOpenKeyExW(HKEY_LOCAL_MACHINE, wide.as_ptr(), 0, KEY_READ, &mut key) } != 0 {
            return (Vec::new(), Vec::new());
        }
        let (mut values, mut subkeys) = (Vec::new(), Vec::new());
        let mut name = vec![0u16; 16_384];
        let mut data = vec![0u8; 65_536];
        for i in 0.. {
            let (mut name_len, mut data_len, mut kind) = (name.len() as u32, data.len() as u32, 0u32);
            // SAFETY: each buffer's length is the one given; nothing is kept past the call.
            let e = unsafe {
                RegEnumValueW(
                    key,
                    i,
                    name.as_mut_ptr(),
                    &mut name_len,
                    std::ptr::null(),
                    &mut kind,
                    data.as_mut_ptr(),
                    &mut data_len,
                )
            };
            if e != 0 {
                break; // (ERROR_NO_MORE_ITEMS, or a value past 64 KB: no driver's is)
            }
            let bytes = &data[..data_len as usize];
            let wide: Vec<u16> = bytes.as_chunks::<2>().0.iter().map(|c| u16::from_le_bytes(*c)).collect();
            let value = match kind {
                REG_SZ | REG_EXPAND_SZ => text(&wide),
                REG_MULTI_SZ => wide
                    .split(|&c| c == 0)
                    .filter(|s| !s.is_empty())
                    .map(String::from_utf16_lossy)
                    .collect::<Vec<_>>()
                    .join("\n"),
                REG_DWORD if bytes.len() == 4 => {
                    u32::from_le_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]).to_string()
                }
                _ => String::new(),
            };
            values.push((String::from_utf16_lossy(&name[..name_len as usize]), value));
        }
        for i in 0.. {
            let mut name_len = name.len() as u32;
            // SAFETY: the name buffer's length is the one given; the optional outputs are null, as allowed.
            let e = unsafe {
                RegEnumKeyExW(
                    key,
                    i,
                    name.as_mut_ptr(),
                    &mut name_len,
                    std::ptr::null(),
                    std::ptr::null_mut(),
                    std::ptr::null_mut(),
                    std::ptr::null_mut(),
                )
            };
            if e != 0 {
                break;
            }
            subkeys.push(String::from_utf16_lossy(&name[..name_len as usize]));
        }
        // SAFETY: the key opened above, closed once.
        unsafe { RegCloseKey(key) };
        (values, subkeys)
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
