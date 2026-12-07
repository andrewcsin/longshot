use core::sync::atomic::AtomicU32;

/// Whether this system has the wait (an old Windows may not: then [`wait_on`] and [`wake_all`] do nothing).
#[must_use]
pub fn available() -> bool {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: a value call.
        unsafe { crate::ffi::hos_wait_bound() != 0 }
    }
    #[cfg(feature = "fake")]
    {
        true
    }
}

/// Waits while `word` holds `expected`, until a [`wake_all`] on it or `ms` milliseconds (it may also return early).
pub fn wait_on(word: &AtomicU32, expected: u32, ms: u32) {
    #[cfg(not(feature = "fake"))]
    // SAFETY: word is a live atomic for the call; the host only reads it (and waits on its address).
    unsafe {
        crate::ffi::hos_wait_on(word.as_ptr(), expected, ms);
    }
    #[cfg(feature = "fake")]
    let _ = (word, expected, ms);
}

/// Locks the guest nn::os mutex at `mutex` as the game's LockMutex does: recursive for the calling thread, waiting
/// while another thread holds it. `c` the guest context of the code that asks (its return address for the host's
/// traces), or null. `true` when another thread held it as it was asked for (the lock waited for it).
pub fn guest_mutex_lock(mutex: u64, c: *mut crate::Ctx) -> bool {
    #[cfg(not(feature = "fake"))]
    // SAFETY: the host looks the mutex up by its guest address; c is null or a live context it only reads.
    unsafe {
        crate::ffi::hos_guest_mutex_lock(mutex, c) != 0
    }
    #[cfg(feature = "fake")]
    {
        let _ = c;
        crate::fake::guest_mutex_locked(mutex)
    }
}

/// Unlocks the guest nn::os mutex at `mutex` that [`guest_mutex_lock`] locked, as the game's UnlockMutex does.
pub fn guest_mutex_unlock(mutex: u64) {
    #[cfg(not(feature = "fake"))]
    // SAFETY: the host looks the mutex up by its guest address.
    unsafe {
        crate::ffi::hos_guest_mutex_unlock(mutex);
    }
    #[cfg(feature = "fake")]
    crate::fake::guest_mutex_unlocked(mutex);
}

/// Wakes every [`wait_on`] on `word`.
pub fn wake_all(word: &AtomicU32) {
    #[cfg(not(feature = "fake"))]
    // SAFETY: the address of a live atomic; the host does not write it.
    unsafe {
        crate::ffi::hos_wake_all(word.as_ptr());
    }
    #[cfg(feature = "fake")]
    let _ = word;
}
