//! Damage taken: the player's life write scaled (host/oot_damage.c, the hook sites `player.lifeHit` and
//! `player.lifeWrite` of host/oot_sites.c).
//!
//! Life is in quarter hearts. Normal keeps the game's result; Half rounds the damage up, so even a one-quarter hit
//! still hurts. Healing is never scaled. The damage site hands over the whole hit, before the game clamps the new life
//! at zero, as the mods' damage rules made it (`crate::rules::hit`: the rules first, then this scale, then heart
//! protection). A hit of 0 that lowers the life is the game holding a life above its maximum to it: left as the game
//! had it.

use guest::GuestCtx;

use crate::layout::sysmods::damage as layout;

/// The Damage taken row.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum DamageScale {
    /// Half, rounded up to the next quarter heart.
    Half,
    /// The game's own.
    #[default]
    Normal,
    /// Double.
    Double,
    /// Quadruple.
    Quadruple,
}

impl DamageScale {
    /// The row's choice (0 Half, 1 Normal, 2 Double, 3 Quadruple): anything else is Normal.
    #[must_use]
    pub fn from_choice(v: i32) -> Self {
        match v {
            0 => DamageScale::Half,
            2 => DamageScale::Double,
            3 => DamageScale::Quadruple,
            _ => DamageScale::Normal,
        }
    }
}

/// The life the player is left with (`hos_oot_damage`): `old` before the hit, `next` as the game would write it,
/// `hit` the damage. Healing (`next` not below `old`) and a hit of 0 keep the game's; heart protection (`protect`, the
/// Debug tab's) keeps the old life; otherwise the scale's damage, never below 0.
#[must_use]
pub fn scaled_life(old: u32, next: u32, hit: u32, scale: DamageScale, protect: bool) -> u32 {
    if next >= old || hit == 0 {
        return next;
    }
    if protect {
        return old;
    }
    // (widened before multiplying, then saturated: no underflow on lethal hits)
    let hit = u64::from(hit);
    let damage = match scale {
        DamageScale::Half => hit.div_ceil(2),
        DamageScale::Double => hit * 2,
        DamageScale::Quadruple => hit * 4,
        DamageScale::Normal => return next,
    };
    u32::try_from(damage).ok().filter(|&d| d < old).map_or(0, |d| old - d)
}

/// Whether `actor` is Link: his actor's vtable (which other actors share), and its resource record named "Player"
/// (`hos_oot_is_player`, host/hos_main.c).
#[must_use]
pub fn is_player(actor: u64) -> bool {
    if crate::mem::read::<u64>(actor, 0) != Some(layout::PLAYER_VTABLE) {
        return false;
    }
    let Some(resource) = layout::ACTOR_RESOURCE.read_ptr(actor) else { return false };
    layout::RESOURCE_NAME_HEAD.read(resource) == Some(layout::PLAYER_NAME_HEAD)
        && layout::RESOURCE_NAME_TAIL.read(resource) == Some(layout::PLAYER_NAME_TAIL)
        && layout::RESOURCE_NAME_END.read(resource) == Some(0)
}

/// A life write that lowers the player's own life (x19 the actor, x13 its life field: the pointer at +7184, plus 8):
/// w12, the new life, becomes [`scaled_life`]'s.
fn life_write(g: &mut GuestCtx<'_>, hit: u32, scale: DamageScale, protect: bool) {
    let (old, next) = (g.w(layout::OLD_REG), g.w(layout::NEW_REG));
    if next >= old {
        return;
    }
    let actor = g.x(layout::ACTOR_REG);
    if !is_player(actor) {
        return;
    }
    let Some(life) = layout::ACTOR_LIFE.read(actor) else { return };
    if g.x(layout::FIELD_REG) != life.wrapping_add(layout::LIFE_VALUE_AT) {
        return;
    }
    g.set_w(layout::NEW_REG, scaled_life(old, next, hit, scale, protect));
}

/// `player.lifeHit`'s logic (`hos_site_life_hit`): the hit is x9, whole, before the game clamped the life at 0, as the
/// mods' damage rules made it. `rules.lifeHit`, the site before this one at the same instruction, may have changed
/// w12: the scale applies to the hit the rules made (`crate::rules::hit`: x9 itself when no rule applied), never x9
/// itself, which a failed cas computes w12 from again.
pub fn life_hit(g: &mut GuestCtx<'_>, scale: DamageScale, protect: bool) {
    let hit = crate::rules::hit(g.x(layout::ACTOR_REG), g.w(layout::OLD_REG), g.w(layout::HIT_REG));
    life_write(g, hit, scale, protect);
}

/// `player.lifeWrite`'s logic (`hos_site_life_write`): the hit is what the write takes off.
pub fn life_written(g: &mut GuestCtx<'_>, scale: DamageScale, protect: bool) {
    let hit = g.w(layout::OLD_REG).wrapping_sub(g.w(layout::NEW_REG));
    life_write(g, hit, scale, protect);
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    #[test]
    fn the_scale_of_a_hit() {
        use DamageScale::*;
        assert_eq!(scaled_life(12, 11, 1, Half, false), 11, "a quarter still hurts at Half");
        assert_eq!(scaled_life(12, 8, 4, Half, false), 10);
        assert_eq!(scaled_life(12, 8, 4, Double, false), 4);
        assert_eq!(scaled_life(12, 8, 4, Quadruple, false), 0, "saturated at 0");
        assert_eq!(scaled_life(12, 0, u32::MAX, Quadruple, false), 0, "no overflow");
        assert_eq!(scaled_life(12, 8, 4, Normal, false), 8);
        assert_eq!(scaled_life(12, 8, 4, Double, true), 12, "heart protection");
        assert_eq!(scaled_life(8, 12, 0, Double, true), 12, "healing is never scaled");
        assert_eq!(scaled_life(16, 12, 0, Double, true), 12, "a life held to its maximum");
        assert_eq!(DamageScale::from_choice(7), Normal);
    }

    #[test]
    fn link_is_told_by_his_resource_name() {
        fake::reset();
        let (actor, res) = (0x9000_0000, 0x9000_0100);
        fake::map(actor, 0x200);
        fake::write_u64(actor, layout::PLAYER_VTABLE);
        fake::write_u64(actor + layout::ACTOR_RESOURCE.offset(), res);
        assert!(!is_player(actor));
        fake::write(res + layout::RESOURCE_NAME_HEAD.offset(), b"Player\0");
        assert!(is_player(actor));
        fake::write(res + layout::RESOURCE_NAME_HEAD.offset(), b"Players");
        assert!(!is_player(actor), "a longer name");
    }

    #[test]
    fn only_his_own_life_field_is_scaled() {
        fake::reset();
        let (actor, res, life) = (0x9000_0000u64, 0x9000_0100u64, 0x9000_0200u64);
        fake::map(actor, 0x2000);
        fake::write_u64(actor, layout::PLAYER_VTABLE);
        fake::write_u64(actor + layout::ACTOR_RESOURCE.offset(), res);
        fake::write(res + layout::RESOURCE_NAME_HEAD.offset(), b"Player\0");
        fake::write_u64(actor + layout::ACTOR_LIFE.offset(), life);
        let mut raw = guest::Ctx::zeroed();
        raw.x[19] = actor;
        raw.x[11] = 12;
        raw.x[12] = 8;
        raw.x[13] = life + 4;
        let mut g = GuestCtx::new(&mut raw);
        life_written(&mut g, DamageScale::Double, false);
        assert_eq!(g.w(12), 8, "another field");
        g.set_x(13, life + layout::LIFE_VALUE_AT);
        life_written(&mut g, DamageScale::Double, false);
        assert_eq!(g.w(12), 4);
    }
}
