//! The mod's handlers on the game's hook sites, each recorded in the undo journal so the mod's stop takes it off.

use api::journal::Live;
use api::{ModCx, ModError};
use game_sites::{Handler, SharedSiteFn, SiteError, SiteId, chain};

/// The handlers' priority in their sites' chains: the middle, as no other handler of these sites needs an order.
const PRIORITY: i32 = 0;

/// Why a handler could not be put on its site.
#[derive(Debug, Clone, Copy, PartialEq, Eq, thiserror::Error)]
pub enum HookError {
    /// `game/sites.def` has no site of that name.
    #[error("the game has no hook site {0}")]
    NoSite(&'static str),
    /// The site refused the handler (an outcome site, or one with as many handlers as it takes).
    #[error(transparent)]
    Site(#[from] SiteError),
}

impl HookError {
    /// A stable code for the error, never changed in meaning.
    #[must_use]
    pub const fn code(&self) -> &'static str {
        match self {
            Self::NoSite(_) => "damage.no_site",
            Self::Site(_) => "damage.site_refused",
        }
    }
}

impl From<HookError> for ModError {
    fn from(e: HookError) -> Self {
        ModError::Refused(e.to_string())
    }
}

/// `handler` put on `site` (one of the manifest's sites), taken off by the journal when the mod stops.
pub(crate) fn add(cx: &mut ModCx<'_>, site: &'static str, handler: SharedSiteFn) -> Result<(), ModError> {
    cx.api.require("hooks.unsafe")?;
    let id = SiteId::by_name(site).ok_or(HookError::NoSite(site))?;
    let handle = chain::add(id, PRIORITY, Handler::Shared(handler)).map_err(HookError::from)?;
    cx.journal().live(Live {
        what: format!("handler on {site}"),
        undo: Box::new(move |_, _| {
            // (a hook already in the chain may still run it: the chain lets the closure go after the grace period)
            chain::remove(handle);
        }),
    });
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_codes_are_stable() {
        assert_eq!(HookError::NoSite("x").code(), "damage.no_site");
        assert_eq!(HookError::Site(SiteError::Full("x")).code(), "damage.site_refused");
    }
}
