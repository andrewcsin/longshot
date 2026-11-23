//! Area names, a system mod: the place a map of the game is, in English (ported from `host/oot_area_names.c`), for
//! the Discord status and any mod that asks (its export `name(map)`).
//!
//! The game names its maps in its data, with the age, a changed state or Master Quest as a suffix: `_Child`,
//! `_Adult`, `_Alternative` (Kakariko after the fire, Zora's Domain frozen), `_MQ`. The suffixes are taken off and the
//! rest looked up; a few places are named by the age (the market's ruins). The rooms of the bosses and of the fights
//! inside a dungeon are maps of their own (`GohmaStage`): they get the fight's name. The names are the places' usual
//! English ones; the game's own, translated, are in its message files and not read here.

/// Each map's place, exact names first (a place named by the age or a state).
const NAMES: &[(&str, &str)] = &[
    // (exact names first: a place named by the age or state)
    ("Market_Adult", "Market Ruins"),
    ("KakarikoVillage_Adult_Alternative", "Kakariko Village"),
    ("ZoraDomain_Adult_Alternative", "Zora's Domain (frozen)"),
    // places
    ("KokiriForest", "Kokiri Forest"),
    ("LostWood", "Lost Woods"),
    ("SacredForestMeadow", "Sacred Forest Meadow"),
    ("HyruleField", "Hyrule Field"),
    ("Market", "Hyrule Market"),
    ("HyruleCastle", "Hyrule Castle"),
    ("GanonCastle", "Ganon's Castle"),
    ("KakarikoVillage", "Kakariko Village"),
    ("Graveyard", "Kakariko Graveyard"),
    ("DeathMountainTrail", "Death Mountain Trail"),
    ("DeathMountainCrater", "Death Mountain Crater"),
    ("GoronCity", "Goron City"),
    ("ZoraRiver", "Zora's River"),
    ("ZoraDomain", "Zora's Domain"),
    ("ZoraFountain", "Zora's Fountain"),
    ("GerudoValley", "Gerudo Valley"),
    ("GerudoFortress", "Gerudo's Fortress"),
    ("HountedWasteland", "Haunted Wasteland"),
    ("DesertColossus", "Desert Colossus"),
    ("SageRoom", "Chamber of Sages"),
    // dungeons
    ("InsideTheDekuTree", "Inside the Deku Tree"),
    ("DodongoCavern", "Dodongo's Cavern"),
    ("InsideJabuJabuBelly", "Inside Jabu-Jabu's Belly"),
    ("ForestTemple", "Forest Temple"),
    ("FireTemple", "Fire Temple"),
    ("WaterTemple", "Water Temple"),
    ("ShadowTemple", "Shadow Temple"),
    ("SpiritTemple", "Spirit Temple"),
    ("BottomOfTheWell", "Bottom of the Well"),
    ("IceCavern", "Ice Cavern"),
    ("GerudoTrainingGround", "Gerudo Training Ground"),
    ("InsideGanonCastle", "Inside Ganon's Castle"),
    ("CrumblingGanonCastle", "Escaping Ganon's Castle"),
    // the bosses' rooms
    ("GohmaStage", "Fighting Queen Gohma"),
    ("DodongoStage", "Fighting King Dodongo"),
    ("BarinadeStage", "Fighting Barinade"),
    ("PhantomGanonStage", "Fighting Phantom Ganon"),
    ("VolvagiaStage", "Fighting Volvagia"),
    ("MorphaStage", "Fighting Morpha"),
    ("BongoBongoStage", "Fighting Bongo Bongo"),
    ("TwinrovaStage", "Fighting Twinrova"),
    ("GanondorfStage", "Fighting Ganondorf"),
    ("GanonStage", "Fighting Ganon"),
    ("FinalBattleField", "The Final Battle"),
    // the fights inside a dungeon
    ("BigOctoStage", "Fighting Big Octo"),
    ("DarkLinkStage", "Fighting Dark Link"),
    ("DeadHandStage", "Fighting Dead Hand"),
    ("DinolfosStage", "Fighting Dinolfos"),
    ("FlareDancerStage", "Fighting Flare Dancer"),
    ("GerudoThiefStage", "Fighting the Gerudo"),
    ("IronKnuckleBlackStage", "Fighting an Iron Knuckle"),
    ("IronKnuckleWhiteStage", "Fighting an Iron Knuckle"),
    ("LizalfosStage", "Fighting Lizalfos"),
    ("MegStage", "Fighting Meg"),
    ("NaboruStage", "Fighting Nabooru"),
    ("StalfosStage", "Fighting Stalfos"),
    ("StalfosWeakStage", "Fighting Stalfos"),
    ("WolfosStage", "Fighting Wolfos"),
    ("WolfosWhiteStage", "Fighting White Wolfos"),
    // the rest
    ("BossRushIntervalRoom", "Boss Rush"),
    ("EnemyMuseum", "Enemy Museum"),
    ("Demo_ShootingLocation_Tapestry_ED", "The Ending"),
];

fn lookup(key: &str) -> Option<&'static str> {
    NAMES.iter().find(|(m, _)| *m == key).map(|(_, n)| *n)
}

/// The place `map` is, in English: from the table, or its name spelt out (a space before each capital that follows
/// a small letter, `_` as a space). `None` for an empty map name.
#[must_use]
pub fn name(map: &str) -> Option<String> {
    if map.is_empty() {
        return None;
    }
    let (key, mq) = match map.strip_suffix("_MQ") {
        Some(k) if !k.is_empty() => (k, true),
        _ => (map, false),
    };
    let found = lookup(key).or_else(|| {
        let k = key.strip_suffix("_Alternative").filter(|k| !k.is_empty()).unwrap_or(key);
        lookup(k).or_else(|| {
            let k2 = k.strip_suffix("_Child").or_else(|| k.strip_suffix("_Adult")).filter(|k| !k.is_empty())?;
            lookup(k2)
        })
    });
    if let Some(n) = found {
        return Some(if mq { format!("{n} (Master Quest)") } else { n.to_owned() });
    }
    // (not in the table: the key as the C left it after its strips, spelt out)
    let mut key = key.strip_suffix("_Alternative").filter(|k| !k.is_empty()).unwrap_or(key);
    if let Some(k) = key.strip_suffix("_Child").or_else(|| key.strip_suffix("_Adult")).filter(|k| !k.is_empty()) {
        key = k;
    }
    let mut out = String::new();
    let mut prev: Option<char> = None;
    for ch in key.chars() {
        let c = if ch == '_' { ' ' } else { ch };
        if prev.is_some_and(|p| p.is_ascii_lowercase()) && c.is_ascii_uppercase() {
            out.push(' ');
        }
        if !(c == ' ' && out.ends_with(' ')) {
            out.push(c);
        }
        prev = Some(ch);
    }
    Some(out.trim_end().to_owned())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_by_the_table_and_its_suffixes() {
        assert_eq!(name("KokiriForest_Child").as_deref(), Some("Kokiri Forest"));
        assert_eq!(name("Market_Adult").as_deref(), Some("Market Ruins"));
        assert_eq!(name("KakarikoVillage_Adult_Alternative").as_deref(), Some("Kakariko Village"));
        assert_eq!(name("ForestTemple_MQ").as_deref(), Some("Forest Temple (Master Quest)"));
        assert_eq!(name("GohmaStage").as_deref(), Some("Fighting Queen Gohma"));
        assert_eq!(name(""), None);
    }

    #[test]
    fn a_map_not_in_the_table_is_spelt_out() {
        assert_eq!(name("SomeNewPlace_Child").as_deref(), Some("Some New Place"));
        assert_eq!(name("Test_Map").as_deref(), Some("Test Map"));
    }
}
