//! NVIDIA's shader cache room: the driver keeps the shaders of every program in one capacity, read from its global
//! profile (1 GB unless the player changed it), and a game that prepares tens of thousands of shaders overflows it, so
//! each start compiles them again. The builder raises it to 10 GB the first time it starts on a PC where it is low
//! ([`auto`]), and `longshot-builder nvidia-cache [--raise]` reads or raises it by hand (the launcher's setting).
//!
//! Windows only (the driver's profile store, NVAPI's `nvapi64.dll` from System32); elsewhere nothing is read or set
//! (Linux builds choose their own per-process cache size). Writing the global profile needs administrator rights: when
//! the process has none, the builder starts itself again with the `runas` verb for this one setting, and the player sees
//! Windows' prompt. It happens when the game is starting in the builder and before a build ([`auto`]); once raised, the
//! capacity has room and nothing more is asked.
//!
//! The decision is made apart from the driver ([`Driver`]) so that it is tested with no NVIDIA GPU or Windows.

/// The capacity the cache is raised to, in MB.
pub const TARGET_MB: u32 = 10240;

/// Below this the cache is too small for the game's shaders: 1 GB is the driver's default.
const ROOM_MB: u32 = 4096;

/// The switch that turns the automatic raise off: `LONGSHOT_NVIDIA_CACHE=0`.
pub const SWITCH: &str = "LONGSHOT_NVIDIA_CACHE";

/// The capacity the driver reports while its shader cache is on: `None` when the cache is off or the driver does not
/// say (a setting it does not know), and `Some(0)` or `Some(u32::MAX)` for no limit.
pub fn enabled_capacity(enabled: Option<u32>, mb: Option<u32>) -> Option<u32> {
    mb.filter(|_| enabled.is_some_and(|v| v != 0))
}

/// Whether `mb` is a limit the game's shaders overflow: any, from 1 MB to under 4 GB.
pub fn needs_room(mb: u32) -> bool {
    (1..ROOM_MB).contains(&mb)
}

/// What the driver says and does, for the decision.
pub trait Driver {
    /// The capacity of the shader cache while it is on ([`enabled_capacity`]); `None` where there is no NVIDIA driver.
    fn capacity(&self) -> std::result::Result<Option<u32>, String>;
    /// Sets the capacity to [`TARGET_MB`] in this process, if it is limited; whether it changed it. Refused without
    /// administrator rights: [`Refused::NeedsAdmin`].
    fn raise_here(&self) -> std::result::Result<bool, Refused>;
    /// Starts the builder again as administrator to do [`Driver::raise_here`] there, and waits for it.
    fn raise_elevated(&self) -> std::result::Result<(), Refused>;
}

/// Why the capacity was not set.
#[derive(Debug)]
pub enum Refused {
    /// The driver wants administrator rights.
    NeedsAdmin,
    /// The player said no to the prompt.
    Declined,
    /// Anything else: the driver's or Windows' own words.
    Failed(String),
}

/// How a raise came out.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Outcome {
    /// No NVIDIA driver, or not Windows.
    Absent,
    /// The cache is off, unlimited or at least 4 GB: nothing to do. The capacity the driver reported, if any.
    Roomy(Option<u32>),
    /// Raised to [`TARGET_MB`] now.
    Raised,
    /// Needs room, and the player declined the administrator prompt.
    Declined,
}

/// Raises the capacity if it is low. `ask`: ask for administrator rights when the driver wants them (`nvidia-cache
/// --raise`); without it ([`auto`]) a limit that needs them is `Declined` and the player is not asked.
pub fn raise(driver: &dyn Driver, ask: bool) -> std::result::Result<Outcome, String> {
    let before = driver.capacity()?;
    let Some(mb) = before else { return Ok(Outcome::Absent) };
    if !needs_room(mb) {
        return Ok(Outcome::Roomy(Some(mb)));
    }
    match driver.raise_here() {
        Ok(_) => Ok(Outcome::Raised),
        Err(Refused::NeedsAdmin) if ask => match driver.raise_elevated() {
            Ok(()) => Ok(Outcome::Raised),
            Err(Refused::Declined) => Ok(Outcome::Declined),
            Err(Refused::NeedsAdmin) => Ok(Outcome::Declined),
            Err(Refused::Failed(why)) => Err(why),
        },
        Err(Refused::NeedsAdmin | Refused::Declined) => Ok(Outcome::Declined),
        Err(Refused::Failed(why)) => Err(why),
    }
}

/// What the builder does before it starts the game or builds one: raise a low capacity, asking for administrator rights
/// if the profile needs them (a player who said no is asked again at the next start, while it is low).
/// `LONGSHOT_NVIDIA_CACHE=0` leaves the driver alone. Never a failure of the start: `Err` says why it was left.
pub fn auto(driver: &dyn Driver, get: impl Fn(&str) -> Option<String>) -> std::result::Result<Outcome, String> {
    if get(SWITCH).is_some_and(|v| crate::switch(&v) == Some(false)) {
        return Ok(Outcome::Roomy(None));
    }
    raise(driver, true)
}

/// The driver of this PC.
pub fn system() -> Box<dyn Driver> {
    #[cfg(windows)]
    {
        Box::new(windows::Nvapi)
    }
    #[cfg(not(windows))]
    {
        Box::new(Absent)
    }
}

#[cfg(not(windows))]
struct Absent;

#[cfg(not(windows))]
impl Driver for Absent {
    fn capacity(&self) -> std::result::Result<Option<u32>, String> {
        Ok(None)
    }
    fn raise_here(&self) -> std::result::Result<bool, Refused> {
        Ok(false)
    }
    fn raise_elevated(&self) -> std::result::Result<(), Refused> {
        Ok(())
    }
}

/// The argument of the builder started as administrator ([`Driver::raise_elevated`]): sets the capacity and nothing else.
pub const ELEVATED_ARG: &str = "--nvidia-cache-elevated";

/// The elevated process's work: `Ok(true)` when it changed the capacity. Windows only.
pub fn raise_in_this_process() -> std::result::Result<bool, Refused> {
    system().raise_here()
}

#[cfg(windows)]
#[allow(unsafe_code)]
mod windows {
    //! NVAPI's driver-settings (DRS) calls, by the interface ids NVIDIA publishes (nvapi_interface.h), through
    //! `nvapi_QueryInterface` from the driver's own library in System32.
    use super::{Driver, Refused, TARGET_MB, enabled_capacity, needs_room};
    use std::{ffi::c_void, os::windows::ffi::OsStrExt, ptr};
    use windows_sys::Win32::{
        Foundation::{CloseHandle, FreeLibrary, WAIT_OBJECT_0},
        System::{
            LibraryLoader::{GetProcAddress, LOAD_LIBRARY_SEARCH_SYSTEM32, LoadLibraryExW},
            Threading::{GetExitCodeProcess, INFINITE, WaitForSingleObject},
        },
        UI::{
            Shell::{SEE_MASK_NOASYNC, SEE_MASK_NOCLOSEPROCESS, SHELLEXECUTEINFOW, ShellExecuteExW},
            WindowsAndMessaging::SW_SHOWNORMAL,
        },
    };

    type Handle = *mut c_void;
    type Query = unsafe extern "C" fn(u32) -> Handle;
    type Init = unsafe extern "C" fn() -> i32;
    type Open = unsafe extern "C" fn(*mut Handle) -> i32;
    type SessionOp = unsafe extern "C" fn(Handle) -> i32;
    type Global = unsafe extern "C" fn(Handle, *mut Handle) -> i32;
    type Get = unsafe extern "C" fn(Handle, Handle, u32, *mut Setting) -> i32;
    type Set = unsafe extern "C" fn(Handle, Handle, *mut Setting) -> i32;
    type Name = unsafe extern "C" fn(u32, *mut u16) -> i32;

    const CACHE_ENABLED: u32 = 0x0019_8fff;
    const CACHE_SIZE: u32 = 0x00ac_8497;
    const NO_SETTING: i32 = -160;
    const NEEDS_ADMIN: i32 = -137;
    /// `ERROR_CANCELLED`: the player closed or refused the elevation prompt.
    const CANCELLED: i32 = 1223;

    /// NVDRS_SETTING_V1 has 4-byte alignment and two 4100-byte value unions. All offsets are DWORD indices into the
    /// published NVIDIA ABI.
    #[repr(transparent)]
    struct Setting([u32; 12320 / 4]);
    impl Setting {
        const ID: usize = 4100 / 4;
        const CURRENT: usize = 8220 / 4;
        fn new() -> Self {
            let mut s = Self([0; 3080]);
            s.0[0] = (1 << 16) | std::mem::size_of::<Self>() as u32;
            s
        }
    }

    struct Library(*mut c_void);
    impl Drop for Library {
        fn drop(&mut self) {
            // SAFETY: the handle LoadLibraryExW returned, released once.
            unsafe {
                FreeLibrary(self.0);
            }
        }
    }

    struct Api {
        _library: Library,
        unload: Init,
        open: Open,
        destroy: SessionOp,
        load: SessionOp,
        save: SessionOp,
        global: Global,
        get: Get,
        set: Set,
        name: Name,
    }

    impl Api {
        fn load() -> Option<Api> {
            let name: Vec<u16> = std::ffi::OsStr::new("nvapi64.dll").encode_wide().chain([0]).collect();
            // SAFETY: only the driver from System32 is loaded (no search of the folder the builder is in or the
            // current one); QueryInterface returns, for each id, the C function with the signature NVIDIA publishes
            // for it, which is what each type here says. The Api owns the library, so the functions never outlive it.
            unsafe {
                let module = LoadLibraryExW(name.as_ptr(), ptr::null_mut(), LOAD_LIBRARY_SEARCH_SYSTEM32);
                if module.is_null() {
                    return None;
                }
                let library = Library(module);
                let query = GetProcAddress(module, b"nvapi_QueryInterface\0".as_ptr())?;
                let query: Query = std::mem::transmute(query);
                macro_rules! function {
                    ($id:literal, $signature:ty) => {{
                        let address = query($id);
                        if address.is_null() {
                            return None;
                        }
                        std::mem::transmute::<Handle, $signature>(address)
                    }};
                }
                let init = function!(0x0150_e828, Init);
                let api = Api {
                    unload: function!(0xd22b_dd7e, Init),
                    open: function!(0x0694_d52e, Open),
                    destroy: function!(0xdad9_cff8, SessionOp),
                    load: function!(0x375d_bd6b, SessionOp),
                    save: function!(0xfcbc_7e14, SessionOp),
                    global: function!(0x617b_ff9f, Global),
                    get: function!(0x73bf_8338, Get),
                    set: function!(0x577d_d202, Set),
                    name: function!(0xd61c_be6e, Name),
                    _library: library,
                };
                (init() == 0).then_some(api)
            }
        }
    }

    impl Drop for Api {
        fn drop(&mut self) {
            // SAFETY: balances the initialization in `load` before the library is released.
            unsafe {
                (self.unload)();
            }
        }
    }

    #[derive(Debug)]
    struct Status(i32);

    impl std::fmt::Display for Status {
        fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
            write!(f, "NVIDIA's driver returned status {}.", self.0)
        }
    }

    fn checked(status: i32) -> std::result::Result<(), Status> {
        if status == 0 { Ok(()) } else { Err(Status(status)) }
    }

    struct Session<'a> {
        api: &'a Api,
        handle: Handle,
    }
    impl Drop for Session<'_> {
        fn drop(&mut self) {
            // SAFETY: the handle was made by the same live driver.
            unsafe {
                (self.api.destroy)(self.handle);
            }
        }
    }

    impl Session<'_> {
        fn dword(&self, profile: Handle, id: u32, default: u32) -> std::result::Result<Option<u32>, Status> {
            let mut setting = Setting::new();
            // SAFETY: a live DRS session and a V1 buffer with its size and version set.
            let status = unsafe { (self.api.get)(self.handle, profile, id, &mut setting) };
            if status == NO_SETTING {
                let mut name = [0u16; 2048];
                // SAFETY: the driver writes a name of at most 2048 UTF-16 units into the buffer.
                let known = unsafe { (self.api.name)(id, name.as_mut_ptr()) } == 0;
                return Ok(known.then_some(default));
            }
            checked(status)?;
            Ok(Some(setting.0[Setting::CURRENT]))
        }

        fn capacity(&self, profile: Handle) -> std::result::Result<Option<u32>, Status> {
            Ok(enabled_capacity(self.dword(profile, CACHE_ENABLED, 1)?, self.dword(profile, CACHE_SIZE, 1024)?))
        }
    }

    fn with_profile<T>(
        operation: impl FnOnce(&Session<'_>, Handle) -> std::result::Result<T, Status>,
    ) -> std::result::Result<Option<T>, Status> {
        let Some(api) = Api::load() else { return Ok(None) };
        let mut handle = ptr::null_mut();
        // SAFETY: the session owns the handle until the profile operation completes.
        unsafe {
            checked((api.open)(&mut handle))?;
        }
        let session = Session { api: &api, handle };
        let mut profile = ptr::null_mut();
        // SAFETY: the session's live handle and a place for the global profile's.
        unsafe {
            checked((api.load)(handle))?;
            checked((api.global)(handle, &mut profile))?;
        }
        operation(&session, profile).map(Some)
    }

    /// The driver, on this PC.
    pub(super) struct Nvapi;

    impl Driver for Nvapi {
        fn capacity(&self) -> std::result::Result<Option<u32>, String> {
            Ok(with_profile(|session, profile| session.capacity(profile)).map_err(|e| e.to_string())?.flatten())
        }

        fn raise_here(&self) -> std::result::Result<bool, Refused> {
            let changed = with_profile(|session, profile| {
                if !session.capacity(profile)?.is_some_and(needs_room) {
                    return Ok(false);
                }
                let mut setting = Setting::new();
                setting.0[Setting::ID] = CACHE_SIZE;
                setting.0[Setting::CURRENT] = TARGET_MB;
                // SAFETY: a live session and profile, and a V1 buffer with its size and version set.
                unsafe {
                    checked((session.api.set)(session.handle, profile, &mut setting))?;
                    checked((session.api.save)(session.handle))?;
                }
                Ok(true)
            });
            match changed {
                Ok(changed) => Ok(changed.unwrap_or(false)),
                Err(Status(NEEDS_ADMIN)) => Err(Refused::NeedsAdmin),
                Err(e) => Err(Refused::Failed(e.to_string())),
            }
        }

        fn raise_elevated(&self) -> std::result::Result<(), Refused> {
            let wide = |s: &std::ffi::OsStr| -> Vec<u16> { s.encode_wide().chain([0]).collect() };
            let exe = std::env::current_exe().map_err(|e| Refused::Failed(e.to_string()))?;
            let exe = wide(exe.as_os_str());
            let verb = wide("runas".as_ref());
            let arg = wide(super::ELEVATED_ARG.as_ref());
            // SAFETY: a zeroed SHELLEXECUTEINFOW with its size, mask, verb, file and parameters set is a valid request;
            // the strings live to the end of this function, and the process handle ShellExecuteExW hands over is
            // closed once, after the wait.
            unsafe {
                let mut info: SHELLEXECUTEINFOW = std::mem::zeroed();
                info.cbSize = std::mem::size_of::<SHELLEXECUTEINFOW>() as u32;
                info.fMask = SEE_MASK_NOASYNC | SEE_MASK_NOCLOSEPROCESS;
                info.lpVerb = verb.as_ptr();
                info.lpFile = exe.as_ptr();
                info.lpParameters = arg.as_ptr();
                info.nShow = SW_SHOWNORMAL;
                if ShellExecuteExW(&mut info) == 0 {
                    let e = std::io::Error::last_os_error();
                    return Err(if e.raw_os_error() == Some(CANCELLED) {
                        Refused::Declined
                    } else {
                        Refused::Failed(format!("Windows did not complete the NVIDIA shader cache request: {e}"))
                    });
                }
                if info.hProcess.is_null() {
                    return Err(Refused::Failed("Windows did not return the driver helper process.".into()));
                }
                let waited = WaitForSingleObject(info.hProcess, INFINITE);
                let mut code = 1;
                let got = GetExitCodeProcess(info.hProcess, &mut code);
                CloseHandle(info.hProcess);
                if waited != WAIT_OBJECT_0 || got == 0 || code != 0 {
                    return Err(Refused::Failed("The driver helper could not raise NVIDIA's shader cache.".into()));
                }
            }
            Ok(())
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::{Cell, RefCell};

    /// A driver that says what it was told and counts what was asked of it.
    struct Fake {
        capacity: Cell<Option<u32>>,
        /// What `raise_here` does: refused without rights, or allowed.
        admin_here: bool,
        /// What the prompt gets: yes, no.
        accepts: bool,
        asked: Cell<u32>,
        log: RefCell<Vec<&'static str>>,
    }

    impl Fake {
        fn new(capacity: Option<u32>, admin_here: bool, accepts: bool) -> Fake {
            Fake { capacity: Cell::new(capacity), admin_here, accepts, asked: Cell::new(0), log: RefCell::default() }
        }
    }

    impl Driver for Fake {
        fn capacity(&self) -> std::result::Result<Option<u32>, String> {
            self.log.borrow_mut().push("read");
            Ok(self.capacity.get())
        }
        fn raise_here(&self) -> std::result::Result<bool, Refused> {
            if !self.admin_here {
                return Err(Refused::NeedsAdmin);
            }
            self.capacity.set(Some(TARGET_MB));
            Ok(true)
        }
        fn raise_elevated(&self) -> std::result::Result<(), Refused> {
            self.asked.set(self.asked.get() + 1);
            if self.accepts {
                self.capacity.set(Some(TARGET_MB));
                Ok(())
            } else {
                Err(Refused::Declined)
            }
        }
    }

    fn none(_: &str) -> Option<String> {
        None
    }

    #[test]
    fn a_cache_that_is_off_unknown_unlimited_or_large_is_left_alone() {
        for (enabled, size) in [
            (Some(0), Some(1024)),
            (None, Some(1024)),
            (Some(1), None),
            (Some(1), Some(0)),
            (Some(1), Some(u32::MAX)),
            (Some(1), Some(4096)),
            (Some(1), Some(10240)),
        ] {
            assert!(enabled_capacity(enabled, size).is_none_or(|mb| !needs_room(mb)), "{enabled:?} {size:?}");
        }
        assert_eq!(enabled_capacity(Some(1), Some(1024)).filter(|&mb| needs_room(mb)), Some(1024));
        assert!(needs_room(1) && needs_room(4095) && !needs_room(0) && !needs_room(4096));
    }

    #[test]
    fn a_low_cache_is_raised_by_the_process_that_may_write_it() {
        let d = Fake::new(Some(1024), true, false);
        assert_eq!(raise(&d, true).unwrap(), Outcome::Raised);
        assert_eq!(d.asked.get(), 0, "no prompt when this process may write it");
        assert_eq!(d.capacity.get(), Some(TARGET_MB));
        assert_eq!(raise(&d, true).unwrap(), Outcome::Roomy(Some(TARGET_MB)), "and nothing the second time");
    }

    #[test]
    fn no_driver_or_a_roomy_cache_asks_nothing() {
        let none_here = Fake::new(None, false, true);
        assert_eq!(raise(&none_here, true).unwrap(), Outcome::Absent);
        let roomy = Fake::new(Some(8192), false, true);
        assert_eq!(raise(&roomy, true).unwrap(), Outcome::Roomy(Some(8192)));
        assert_eq!(none_here.asked.get() + roomy.asked.get(), 0);
    }

    #[test]
    fn a_start_asks_for_administrator_rights_when_it_needs_them_and_asks_again_after_a_no() {
        let no = Fake::new(Some(1024), false, false);
        assert_eq!(auto(&no, none).unwrap(), Outcome::Declined);
        assert_eq!(auto(&no, none).unwrap(), Outcome::Declined);
        assert_eq!((no.asked.get(), no.capacity.get()), (2, Some(1024)), "asked at each start, left as it was");
        let yes = Fake::new(Some(1024), false, true);
        assert_eq!(auto(&yes, none).unwrap(), Outcome::Raised);
        assert_eq!(auto(&yes, none).unwrap(), Outcome::Roomy(Some(TARGET_MB)));
        assert_eq!(
            (yes.asked.get(), yes.capacity.get()),
            (1, Some(TARGET_MB)),
            "once it has room, nothing more is asked"
        );
    }

    #[test]
    fn a_start_raises_the_cache_without_a_prompt_where_the_process_may_write_the_profile() {
        let d = Fake::new(Some(1024), true, false);
        assert_eq!(auto(&d, none).unwrap(), Outcome::Raised);
        assert_eq!(d.asked.get(), 0);
    }

    #[test]
    fn the_switch_leaves_the_driver_alone() {
        let d = Fake::new(Some(1024), true, true);
        let off = |k: &str| (k == SWITCH).then(|| "0".to_string());
        assert_eq!(auto(&d, off).unwrap(), Outcome::Roomy(None));
        assert!(d.log.borrow().is_empty(), "not even read");
        assert_eq!(d.capacity.get(), Some(1024));
        let on = |k: &str| (k == SWITCH).then(|| "1".to_string());
        assert_eq!(auto(&d, on).unwrap(), Outcome::Raised);
    }
}
