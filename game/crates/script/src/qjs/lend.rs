//! Lending a borrow to code the interpreter calls back: the API's services and the main thread's token reach a mod's
//! native functions (QuickJS calls them with only its context) for the length of one host call, and no longer.
//!
//! [`LentMut::lend`] keeps a `&mut T` for the length of a closure; inside it, [`LentMut::take`] hands the borrow out
//! once at a time (a nested take, from a callback the borrower runs, gets `None`), so two `&mut T` never live at once.
//! [`LentRef`] is the same for a shared borrow. Both put back what they held before when they end, so lends nest.

use std::cell::Cell;
use std::ptr::NonNull;

/// A `&mut T` lent for the length of a call.
pub(crate) struct LentMut<T: ?Sized + 'static> {
    ptr: Cell<Option<NonNull<T>>>,
}

impl<T: ?Sized + 'static> Default for LentMut<T> {
    fn default() -> Self {
        Self { ptr: Cell::new(None) }
    }
}

impl<T: ?Sized + 'static> LentMut<T> {
    /// `t` lent while `f` runs.
    pub fn lend<R>(&self, t: &mut T, f: impl FnOnce() -> R) -> R {
        // (the pointer lives in the cell only while `f` runs: it is put back to what it was before `f` returns, and a
        // panic aborts the game, so no unwind skips that; `t` stays borrowed by this frame, unused, meanwhile)
        let before = self.ptr.replace(Some(NonNull::from(t)));
        let r = f();
        self.ptr.set(before);
        r
    }

    /// The lent borrow for the length of `f` (`None` when none is lent, or it is out already).
    pub fn take<R>(&self, f: impl FnOnce(Option<&mut T>) -> R) -> R {
        let p = self.ptr.take();
        let r = match p {
            // SAFETY: lent by `lend`, still within its call (it is put back below before `lend` can return), and out of
            // the cell while `f` holds it, so no other `&mut` to it is made meanwhile.
            Some(mut p) => f(Some(unsafe { p.as_mut() })),
            None => f(None),
        };
        self.ptr.set(p);
        r
    }

    /// Whether a borrow is lent now (and not out).
    pub fn is_lent(&self) -> bool {
        let p = self.ptr.get();
        p.is_some()
    }
}

/// A `&T` lent for the length of a call.
pub(crate) struct LentRef<T: 'static> {
    ptr: Cell<Option<NonNull<T>>>,
}

impl<T: 'static> Default for LentRef<T> {
    fn default() -> Self {
        Self { ptr: Cell::new(None) }
    }
}

impl<T: 'static> LentRef<T> {
    /// `t` lent while `f` runs.
    pub fn lend<R>(&self, t: &T, f: impl FnOnce() -> R) -> R {
        let before = self.ptr.replace(Some(NonNull::from(t)));
        let r = f();
        self.ptr.set(before);
        r
    }

    /// The lent borrow for the length of `f`, if any.
    pub fn with<R>(&self, f: impl FnOnce(Option<&T>) -> R) -> R {
        match self.ptr.get() {
            // SAFETY: lent by `lend` for at least as long as this call (put back before it returns); shared borrows
            // may alias.
            Some(p) => f(Some(unsafe { p.as_ref() })),
            None => f(None),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_lent_borrow_is_handed_out_once_at_a_time() {
        let lent: LentMut<Vec<i32>> = LentMut::default();
        let mut v = vec![1];
        lent.lend(&mut v, || {
            lent.take(|got| {
                let got = got.expect("lent");
                got.push(2);
                // (a nested take while it is out gets nothing)
                lent.take(|inner| assert!(inner.is_none()));
            });
            lent.take(|got| got.expect("back").push(3));
        });
        assert!(!lent.is_lent());
        assert_eq!(v, [1, 2, 3]);
    }

    #[test]
    fn a_shared_lend_ends_with_its_call() {
        let lent: LentRef<u32> = LentRef::default();
        let x = 5;
        lent.lend(&x, || lent.with(|v| assert_eq!(v, Some(&5))));
        lent.with(|v| assert!(v.is_none()));
    }
}
