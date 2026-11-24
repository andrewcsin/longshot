//! The system mods' game: the registers their sites hand over, the fields of the game's records they read and write,
//! and the fixed addresses of build e0f3ccfa (Ocarina of Time 1.1.1) the C named. One section a feature, in the order
//! of `crate::sysmods`.
//!
//! A callback naming an address belongs to that build (docs/dev/reference/hooks.md): the addresses here are absolute,
//! as the workspace's C has them. Where a build names one (`locations.def`), it is a [`crate::locations::Location`]
//! instead and not repeated here.

use guest::GameFn;

use crate::mem::Field;

/// What several features read: the game's event manager.
pub mod shared {
    use super::Field;

    /// The pointer to the event manager's pointer (`0x84c9e090`). (also layout::state)
    pub const EVENT_MGR_HOLDER: u64 = 0x84c9_e090;
    /// The event manager's active event, the field the game's `SeqQueryIsEventRunning` reads: not 0 while an event (a
    /// conversation, a cutscene) runs. (also layout::state)
    pub const EVENT_ACTIVE: Field<u64> = Field::new(0x68);
}

/// Field of view: the hook site `camera.lens` (after the camera update loads its vertical angle into s0; x19 the
/// camera), before the game builds its projection (including the cached half-angle tangent CPU culling uses).
pub mod fov {
    use super::Field;

    /// The camera, at the site.
    pub const CAMERA_REG: usize = 19;
    /// The vertical angle the game just loaded, in radians (`s0`).
    pub const ANGLE_VREG: usize = 0;
    /// A camera's views.
    pub const CAMERA_VIEWS: Field<u64> = Field::new(0x18);
    /// The views' first: the view the camera builds.
    pub const VIEWS_FIRST: Field<u64> = Field::new(8);
    /// The vtable of `sead::LookAtCamera`: only such a view is a gameplay view.
    pub const LOOK_AT_CAMERA_VTABLE: u64 = 0x84c1_8a88;
    /// The pointer to CameraMgr's pointer (`0x84ca6bc0`). (also layout::camera: the free view makes the same check)
    pub const CAMERA_MGR_HOLDER: u64 = 0x84ca_6bc0;
    /// CameraMgr's count of cameras.
    pub const CAMERA_MGR_COUNT: Field<u32> = Field::new(32);
    /// CameraMgr's cameras: the first is camera zero, the one that supplies the gameplay view.
    pub const CAMERA_MGR_CAMERAS: Field<u64> = Field::new(40);
    /// A camera's view (camera zero's is the gameplay view).
    pub const CAMERA_VIEW: Field<u64> = Field::new(120);
    /// The smallest vertical lens the scaled angle keeps: 5 degrees, in radians.
    pub const ANGLE_MIN: f32 = 0.087_266_46;
    /// The largest: 140 degrees, in radians.
    pub const ANGLE_MAX: f32 = 2.443_461;
    /// An angle at or past this (pi) is no lens.
    pub const ANGLE_PI: f32 = core::f32::consts::PI;
    /// The percentages the row takes; anything else is 100.
    pub const PERCENT_RANGE: core::ops::RangeInclusive<i32> = 50..=150;
}

/// Text speed and Text size: the hook site `text.letterStep`, in f_80b1e140, the step of a text pane's letter
/// animation (a LetterAnimControl, the panes with "LetterAnimOn" user data: dialogue, Navi, signs).
pub mod text {
    use super::Field;

    /// The pane's letter count (w9, the control's +0x6e): 0, no letters, and the game goes to its return.
    pub const LETTER_COUNT_REG: usize = 9;
    /// The LetterAnimControl (x19).
    pub const ANIM_REG: usize = 19;
    /// The step's time (s0), which moves the letters' clock (+0x60 += rate +0x4c * time) and the pauses' timer
    /// (+0x58 -= time). The auto-advance timer (+0x5c, before) keeps the game's time.
    pub const STEP_VREG: usize = 0;
    /// The control's game pane wrapper.
    pub const ANIM_WRAPPER: Field<u64> = Field::new(0x28);
    /// The wrapper's Layout2 text box pane: 0 while the pane is not set up yet.
    pub const WRAPPER_PANE: Field<u64> = Field::new(0x08);
    /// The wrapper's text 2D scale across (the diagonal's first; 0.8 for dialogue), a float's bits.
    pub const WRAPPER_SCALE_X: Field<u32> = Field::new(0x28);
    /// ... and up.
    pub const WRAPPER_SCALE_Y: Field<u32> = Field::new(0x38);
    /// How many scaled fields are remembered (only the text on screen is stepped: a new one takes the place of the
    /// one stepped longest ago, whose text is gone).
    pub const KEPT_FIELDS: usize = 64;
}

/// Damage taken: the hook sites `player.lifeHit` (before the damage's cas: the hit in x9, whole, before the game
/// clamped the life at 0) and `player.lifeWrite` (before the other cas).
pub mod damage {
    use super::Field;

    /// The hit, at `player.lifeHit`.
    pub const HIT_REG: usize = 9;
    /// The life before the write (w11), quarter hearts.
    pub const OLD_REG: usize = 11;
    /// The life the game writes (w12): what the site may change.
    pub const NEW_REG: usize = 12;
    /// The life field written (x13).
    pub const FIELD_REG: usize = 13;
    /// The actor (x19).
    pub const ACTOR_REG: usize = 19;
    /// The actor's life record: its life field is this pointer plus [`LIFE_VALUE_AT`].
    pub const ACTOR_LIFE: Field<u64> = Field::new(7184);
    /// The life's place in the life record.
    pub const LIFE_VALUE_AT: u64 = 8;
    /// The vtable Link's actor has (other actors share it: [`ACTOR_RESOURCE`]'s name tells Link). (also layout::debug)
    pub const PLAYER_VTABLE: u64 = 0x84b6_c460;
    /// The actor's resource record. (also layout::debug)
    pub const ACTOR_RESOURCE: Field<u64> = Field::new(16);
    /// The resource's name, its first four bytes. (also layout::debug)
    pub const RESOURCE_NAME_HEAD: Field<u32> = Field::new(88);
    /// "Play", as the little-endian word.
    pub const PLAYER_NAME_HEAD: u32 = 0x7961_6c50;
    /// The name's next two bytes.
    pub const RESOURCE_NAME_TAIL: Field<u16> = Field::new(92);
    /// "er", as the little-endian half word.
    pub const PLAYER_NAME_TAIL: u16 = 0x7265;
    /// The byte after "Player": its NUL.
    pub const RESOURCE_NAME_END: Field<u8> = Field::new(94);
}

/// Sprint: the hook sites `sprint.link` (Link's movement update, f_804caa80 at 0x804ce798, after its load of Link's
/// input flags into x10, for the sprint's start and keep tests) and `sprint.stance` (the stance and camera update,
/// f_80c225d0 at 0x80c27f3c, after its load of the same flags' low byte into x8). Link is x19 at both.
pub mod sprint {
    use super::Field;

    /// Link, at both sites.
    pub const LINK_REG: usize = 19;
    /// Link's input flags, at `sprint.link`.
    pub const LINK_FLAGS_REG: usize = 10;
    /// Their low byte, at `sprint.stance`.
    pub const STANCE_FLAGS_REG: usize = 8;
    /// The flags' dash input (bit 4 of the word at `*(Link + 0x50)`): the bit the game sets itself for the run that
    /// follows a roll.
    pub const DASH_INPUT: u64 = 0x10;
    /// Link's actor class.
    pub const LINK_CLASS: u64 = 0x84b6_dfc0;
    /// The pointer to the actor manager's pointer. (also layout::spawn)
    pub const ACTOR_MGR_HOLDER: u64 = 0x84c9_e0d0;
    /// The actor manager's class.
    pub const ACTOR_MGR_CLASS: u64 = 0x84bf_fe68;
    /// The actor manager's controlled one: the Link the player controls.
    pub const MGR_CONTROLLED: Field<u64> = Field::new(0x470);
    /// The controlled one's class.
    pub const CONTROLLED_CLASS: u64 = 0x84b6_9698;
    /// The controlled one's actor, which must be Link's own (Link's class has one more instance the player does not
    /// control).
    pub const CONTROLLED_ACTOR: Field<u64> = Field::new(0x18);
    /// Link's actor.
    pub const LINK_ACTOR: Field<u64> = Field::new(0x18);
    /// The actor's components (`[[[[Link +0x18] +0x270] +0x188] +0x1c0]` is his state).
    pub const ACTOR_COMPONENTS: Field<u64> = Field::new(0x270);
    /// ... the movement.
    pub const COMPONENTS_MOVEMENT: Field<u64> = Field::new(0x188);
    /// ... its state machine's current state.
    pub const MOVEMENT_STATE: Field<u64> = Field::new(0x1c0);
    /// The state's id, the field the movement update compares with 1 (Walk) at 0x804ced50 before the game starts a
    /// sprint.
    pub const STATE_ID: Field<i32> = Field::new(0x28);
    /// A state id that wraps another: its inner id is at [`STATE_INNER_ID`].
    pub const STATE_WRAPS: i32 = 0x11a;
    /// The wrapped state's id.
    pub const STATE_INNER_ID: Field<i32> = Field::new(0x4c);
    /// Link's position in the actor at Link +0x18: x, y, z floats. (also layout::state_tap)
    pub const ACTOR_POS: u64 = 0x31c;
}

/// Widescreen and ultrawide: the hook sites `wide.*` and `ui.*`, each after one of the game's instructions
/// (host/oot_wide_sites.c), and the HUD's layouts (host/hos_wide_ui.c).
pub mod wide {
    use super::{Field, GameFn};

    /// 16:9, the game's ratio.
    pub const SIXTEEN_NINE: f32 = 16.0 / 9.0;
    /// A ratio within this of 16:9 is 16:9.
    pub const RATIO_NEAR: f32 = 0.01;
    /// The size register at `wide.outSize`, `wide.outSizeOther` and `wide.sceneSize`, just made by its `movk`
    /// (`{2560, 1440}` the picture's, `{1920, 1080}` the scene's).
    pub const SIZE_REG: usize = 8;
    /// Where sead's perspective projection keeps its ratio (culling reads it there).
    pub const PROJECTION_RATIO: Field<u32> = Field::new(0xb0);
    /// `wide.cameraRatio`: the camera's ratio just loaded (`ldr s0, [x19, #0x140]`), copied into the projection the
    /// renderer reads: nothing stored back.
    pub const CAMERA_RATIO: RatioSite = RatioSite { vreg: 0, base: None };
    /// `wide.projectionRatio` (sead's perspective projection's matrix update, `ldp s0, s1, [x0, #0xac]`): the ratio in
    /// s1, the projection in x0.
    pub const PROJECTION_RATIO_SITE: RatioSite = RatioSite { vreg: 1, base: Some(0) };
    /// `wide.projectionRatioCopy` (an inlined copy): s3, x21.
    pub const PROJECTION_RATIO_COPY: RatioSite = RatioSite { vreg: 3, base: Some(21) };
    /// `wide.projectionRatioCopy2`: s3, x0.
    pub const PROJECTION_RATIO_COPY2: RatioSite = RatioSite { vreg: 3, base: Some(0) };
    /// `wide.projectionRatioCopy3`: s1, x2.
    pub const PROJECTION_RATIO_COPY3: RatioSite = RatioSite { vreg: 1, base: Some(2) };

    /// A site where a ratio was just loaded into `s<vreg>`, and (`base`) the register holding the projection it is
    /// stored back to.
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    pub struct RatioSite {
        /// The vector register holding the ratio.
        pub vreg: usize,
        /// The register holding the projection, `None` when nothing is stored back.
        pub base: Option<usize>,
    }

    /// `wide.clearance`: the camera's near-plane clearance (`ldr s10, [x19, #0x51c]`), at main+0x71a844.
    pub const CLEARANCE: ClearanceSite = ClearanceSite { vreg: 10, main_offset: 0x71_a844 };
    /// `wide.clearanceFollow`: its follow-up branch's `ldr s14, [x19, #0x51c]`, at main+0x71b624.
    pub const CLEARANCE_FOLLOW: ClearanceSite = ClearanceSite { vreg: 14, main_offset: 0x71_b624 };

    /// A clearance site: the register its ratio is in, and its place in main (for the diagnostics' log).
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    pub struct ClearanceSite {
        /// The vector register.
        pub vreg: usize,
        /// The site's offset in main.
        pub main_offset: u32,
    }

    /// `wide.hud`: the 2D canvas, x0 (after the canvas setup's `ldp q1, q4, [x2]`).
    pub const HUD_CANVAS_REG: usize = 0;
    /// The canvas's screen, this far before it: its first word is the screen's vtable.
    pub const HUD_CANVAS_SCREEN_BACK: u64 = 0x1b8;
    /// The UI projection's across row (q1).
    pub const HUD_ROW_X_VREG: usize = 1;
    /// ... its up row (q4).
    pub const HUD_ROW_Y_VREG: usize = 4;
    /// The UI's full-screen orthographic projection across (a 3840 x 2160 grid): only that projection is scaled.
    pub const UI_M00: f32 = 2.0 / 3840.0;
    /// ... and up (the second lane of the up row).
    pub const UI_M11: f32 = 2.0 / 2160.0;

    /// `wide.bubble` (after `fmul s1, s2, s1`): the speech bubble's place across times 1920 (s0) ...
    pub const BUBBLE_X_VREG: usize = 0;
    /// ... and up times 1080 (s1).
    pub const BUBBLE_Y_VREG: usize = 1;

    /// `wide.movie` (after the movie layer's draw `ldp x9, x8, [x19, #0x18]`): the frame register its viewport is
    /// kept below (x29).
    pub const MOVIE_FRAME_REG: usize = 29;
    /// The viewport, this far below the frame.
    pub const MOVIE_VIEWPORT_BELOW: u64 = 40;
    /// The viewport's min x (a float's bits; x29 - 32).
    pub const MOVIE_MIN_X: Field<u32> = Field::new(8);
    /// The viewport's max x (x29 - 24).
    pub const MOVIE_MAX_X: Field<u32> = Field::new(16);
    /// The viewport's min y (x29 - 28).
    pub const MOVIE_MIN_Y: Field<u32> = Field::new(12);
    /// The viewport's max y (x29 - 20).
    pub const MOVIE_MAX_Y: Field<u32> = Field::new(20);
    /// A picture narrower than 16:9 by this much (its ratio below 16:9 times it) letterboxes a movie.
    pub const MOVIE_NARROW: f32 = 0.99;

    /// `wide.savePicture`: `SetViewport(x, y, w, h)` in w1-w4, after the viewport helper's (f_802a46e0) `ldr x8, [x8]`,
    /// before its `blr x8`.
    pub const SAVE_X_REG: usize = 1;
    /// ... y.
    pub const SAVE_Y_REG: usize = 2;
    /// ... width.
    pub const SAVE_W_REG: usize = 3;
    /// ... height.
    pub const SAVE_H_REG: usize = 4;
    /// The save picture's texture (its JPEG), across.
    pub const SAVE_W: u32 = 543;
    /// ... and up.
    pub const SAVE_H: u32 = 306;

    /// `ui.calcDirty` (x0 the pane, w8 its dirty bits just loaded) and `ui.paneDirty` (w8): the bits register.
    pub const DIRTY_REG: usize = 8;
    /// The pane at `ui.calcDirty`.
    pub const CALC_PANE_REG: usize = 0;
    /// The dirty bit that has f_8154caa0 remake a pane's transform (f_8154cab0).
    pub const DIRTY_TRANSFORM: u32 = 0x40;
    /// The dirty bit that has the game remake a pane's rectangle.
    pub const DIRTY_RECT: u32 = 4;
    /// `ui.paneParent` (after `ldr w8, [x0, #0x30]`): the parent pane (x0).
    pub const PARENT_REG: usize = 0;
    /// `ui.panePlaced` (after `stur d3, [x19, #0x4c]`): the pane whose translation was just stored (x19).
    pub const PLACED_REG: usize = 19;
    /// `ui.paneSize` (after `ldp s0, s1, [x0, #0x58]`, f_8154ac30): the pane (x0), its drawn width in s0 and height in
    /// s1.
    pub const SIZE_PANE_REG: usize = 0;
    /// The drawn width.
    pub const SIZE_W_VREG: usize = 0;
    /// The drawn height.
    pub const SIZE_H_VREG: usize = 1;
    /// `ui.layoutBuilt` (after `add x0, x19, #0x10`: f_81545d60 returned): the layout whose panes were just built.
    pub const BUILT_LAYOUT_REG: usize = 19;
    /// `ui.pictureConstants` (after `ldp x8, x9, [sp, #8]`): the drawer (x19) ...
    pub const BG_DRAWER_REG: usize = 19;
    /// ... the pane (x20) ...
    pub const BG_PANE_REG: usize = 20;
    /// ... and what it draws with (x23): its +0x18 and +0x20 are the pack's other two arguments.
    pub const BG_INFO_REG: usize = 23;
    /// The packed constants, as the drawer will keep them (x8, x9 after the pack).
    pub const BG_PACKED_X8: usize = 8;
    /// ... the second word.
    pub const BG_PACKED_X9: usize = 9;
    /// `ui.pictureDraw` (the start of f_81550720): the drawer (x0) ...
    pub const DRAW_DRAWER_REG: usize = 0;
    /// ... and what it draws with (x1).
    pub const DRAW_WITH_REG: usize = 1;

    /// A layout's file resource (the UIL header).
    pub const LAYOUT_RES: Field<u64> = Field::new(0xf8);
    /// The resource's layout name (a guest string).
    pub const RES_NAME: Field<u64> = Field::new(0x18);
    /// The resource's pane names: one string pointer a pane, in the panes' order.
    pub const RES_PANE_NAMES: Field<u64> = Field::new(0x20);
    /// A layout's panes (an array of [`PANE_SIZE`] each).
    pub const LAYOUT_PANES: Field<u64> = Field::new(0x100);
    /// A layout's pane count (its low 16 bits).
    pub const LAYOUT_COUNT: Field<u32> = Field::new(0x13c);
    /// One pane's size in the array.
    pub const PANE_SIZE: u64 = 0xb0;
    /// A pane's dirty bits (its first word).
    pub const PANE_DIRTY: Field<u32> = Field::new(0);
    /// A pane's layout.
    pub const PANE_LAYOUT: Field<u64> = Field::new(0x18);
    /// A pane's final 3x4 transform, by rows (+0x28 ... +0x54): 12 floats; the translation is each row's last.
    pub const PANE_TRANSFORM: u64 = 0x28;
    /// The transform's across scale (row 0, column 0).
    pub const PANE_XX: Field<f32> = Field::new(0x28);
    /// The transform's up scale (row 1, column 1).
    pub const PANE_YY: Field<f32> = Field::new(0x38);
    /// The translation across.
    pub const PANE_X: Field<f32> = Field::new(0x4c);
    /// The translation up.
    pub const PANE_Y: Field<f32> = Field::new(0x50);
    /// The pane's own width.
    pub const PANE_W: Field<f32> = Field::new(0x58);
    /// The pane's own height.
    pub const PANE_H: Field<f32> = Field::new(0x5c);
    /// The pane's flags: its type at bits 22-25, its origin at bits 11-17 (across `% 3`, up `/ 3 % 3`: f_8154a820).
    pub const PANE_FLAGS: Field<u32> = Field::new(0xa8);
    /// The flags' type's shift.
    pub const PANE_TYPE_SHIFT: u32 = 22;
    /// The flags' origin's shift.
    pub const PANE_ORIGIN_SHIFT: u32 = 11;
    /// The canvas's half width (every layout's canvas is 3840 x 2160).
    pub const CANVAS_HALF: f32 = 1920.0;
    /// The canvas's half height.
    pub const CANVAS_HALF_Y: f32 = 1080.0;

    /// The pause menu's background: a picture's record on the stack of f_815505b0, at `sp + 0x54`.
    pub const REC_AT: u64 = 0x54;
    /// Where the pack returns its constants (`x8`): `sp + 8`, three words.
    pub const REC_OUT: u64 = 8;
    /// The record's 3x4 matrix, by rows (16 bytes a row, the translation the last of each).
    pub const REC_MTX: u64 = 0x40;
    /// The record's size across.
    pub const REC_SIZE: Field<f32> = Field::new(0xb0);
    /// The record's texture count (its low 3 bits).
    pub const REC_TEXTURES: Field<u32> = Field::new(0x630);
    /// Each texture's corner coordinates (top left, top right, bottom left, bottom right; u, v each: 8 floats), by
    /// f_8154f510's table at 0x83e80630.
    pub const REC_UV: [u64; 6] = [0xc0, 0x110, 0x150, 0x1a0, 0x1e0, 0x230];
    /// What the drawer keeps of a pack (three words).
    pub const DRAWER_PACKED: u64 = 0x48;
    /// What it draws with: its words at +0x18 and +0x20 are the pack's other arguments.
    pub const INFO_PACK_A: Field<u64> = Field::new(0x18);
    /// ... the second.
    pub const INFO_PACK_B: Field<u64> = Field::new(0x20);
    /// f_8154f1c0(record, a, b): packs a picture's record into the frame's constants, returning them through x8.
    pub const BG_PACK: GameFn = GameFn(0x8154_f1c0);
    /// f_81550720(drawer, with): draws a drawer with the constants it keeps.
    pub const BG_DRAW: GameFn = GameFn(0x8155_0720);

    /// The HUD screens' update (0x802f1380, which the builder wraps in `hos_gameplay_hud_screen`): the screen (x0).
    pub const HUD_SCREEN_REG: usize = 0;
    /// The screen's canvas projections: two 4x4 float matrices from `screen + 0x1b8 + 8`, the second flipping up.
    pub const HUD_PROJECTION: u64 = 0x1b8 + 8;
    /// The four floats of the projections whose zero collapses a draw: across and up of each (by the float's index).
    pub const HUD_PROJECTION_SCALES: [u64; 4] = [0, 5, 16, 21];
    /// UIMapMenuScreen's vtable: it runs both maps (the minimap and the pause menu's).
    pub const MAP_SCREEN_VTABLE: u64 = 0x84c0_8300;
    /// UIMapMenuScreen's IsMiniMap byte: 1 while it draws the minimap.
    pub const MAP_IS_MINIMAP: Field<u8> = Field::new(0x2350);
    /// The gameplay HUD's screens, by vtable: UIPlayerStatusScreen (hearts, magic, items), PlayerStatus3D_00 (the dive
    /// gauge), UIDoCommandScreen (the action prompts), UIActionGuideScreen, UICtrlGuideScreen, UIHorseGaugeScreen.
    pub const GAMEPLAY_HUD_VTABLES: [u64; 6] =
        [0x84c0_b710, 0x84c0_afe0, 0x84c0_5a50, 0x84c0_2d48, 0x84c0_5318, 0x84c0_7400];
}

/// Skip title screen: the hook sites `menu.buttonWait` and `menu.buttonWaitNoDecideAnim` (entry: a sequence node
/// starts waiting for a press of a screen's button).
pub mod skip_title {
    use super::Field;

    /// The node (x0).
    pub const NODE_REG: usize = 0;
    /// The node's ScreenName input: `[[node + 0xe8] & !3]` is the name's text.
    pub const NODE_SCREEN_INPUT: Field<u64> = Field::new(0xe8);
    /// The input pointer's tag bits, cleared before it is read.
    pub const INPUT_TAG: u64 = 3;
    /// The most bytes of a screen's name read (the C's 48-byte buffer, its NUL included).
    pub const SCREEN_NAME_MAX: usize = 47;
    /// The build whose offset this is (its main build id): the two sites belong to it.
    pub const SITES_BUILD: &str = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";
}

/// Cheats (the mods' Atmosphere cheat files): the regions their addresses count from.
pub mod cheats {
    /// The heap's base: region 1 (`HOS_HEAP_BASE`).
    pub const HEAP_BASE: u64 = 0x10_0000_0000;
}

/// Shadow resolution (the hook site `shadow.cascadeSize`, after the game rounded this frame's cascade size to a
/// multiple of 8, before it stores it; x19 the shadow object) and steady sun shadows (`shadow.fitBasis`, x19 the
/// cascade, after the light basis main+0x713620; `shadow.fitBox`, x20 the cascade, where the box fit's modes meet,
/// main+0x713efc).
pub mod shadows {
    use super::Field;

    /// The shadow object, at `shadow.cascadeSize`.
    pub const SHADOW_REG: usize = 19;
    /// The rounded size (w23).
    pub const SIZE_REG: usize = 23;
    /// The sun's shadow object's vtable.
    pub const SUN_SHADOW_VTABLE: u64 = 0x84ba_a0a8;
    /// The largest of the game's running quality level's entries (the size it uses is 1600).
    pub const SIZE_HIGH: u32 = 2200;
    /// The game's highest level's size.
    pub const SIZE_HIGHEST: u32 = 3072;

    /// The cascade, at `shadow.fitBasis`.
    pub const FIT_BASIS_REG: usize = 19;
    /// The cascade, at `shadow.fitBox`.
    pub const FIT_BOX_REG: usize = 20;
    /// The slice's bounds at `shadow.fitBox`: min x (s5), max x (s4), min y (s2), max y (s3).
    pub const FIT_BOX_VREGS: [usize; 4] = [5, 4, 2, 3];
    /// main's base, which the fit's addresses count from.
    pub const FIT_MAIN: u64 = 0x8002_0000;
    /// The pointer to the scene.
    pub const SCENE_SLOT: u64 = FIT_MAIN + 0x4e3_e258;
    /// The scene's vtable.
    pub const SCENE_VTABLE: u64 = FIT_MAIN + 0x4b8_95b0;
    /// The scene's renderer.
    pub const SCENE_RENDERER: Field<u64> = Field::new(0x1e8);
    /// The renderer's vtable.
    pub const RENDERER_VTABLE: u64 = FIT_MAIN + 0x4b8_bc00;
    /// The renderer's sun shadow object (its vtable [`SUN_SHADOW_VTABLE`]).
    pub const RENDERER_SUN: Field<u64> = Field::new(0xb30);
    /// The sun shadow's state.
    pub const SUN_STATE: Field<u64> = Field::new(8);
    /// The sun shadow's map size, texels a side.
    pub const SUN_MAP_SIZE: Field<u32> = Field::new(0xe0);
    /// The state's view.
    pub const STATE_VIEW: Field<u64> = Field::new(0xd60);
    /// The view's cascade 0.
    pub const VIEW_CASCADE0: Field<u64> = Field::new(0x390);
    /// The cascade's warp after the basis: a 4x4 float matrix, none but the depth axis's sign on the nearest.
    pub const CASCADE_WARP: u64 = 0x188;
    /// The cascade's light basis: three rows of four floats (row 2 the sun's direction, each row's last its origin).
    pub const CASCADE_BASIS: u64 = 0x158;
    /// The slice's near distance.
    pub const CASCADE_NEAR: Field<f32> = Field::new(0x144);
    /// The slice's far distance.
    pub const CASCADE_FAR: Field<f32> = Field::new(0x154);
    /// The view's projection: its across scale ...
    pub const CASCADE_P00: Field<f32> = Field::new(0x318);
    /// ... and its up scale.
    pub const CASCADE_P11: Field<f32> = Field::new(0x318 + 0x14);
    /// The camera's view: three rows of four floats, world to view.
    pub const CASCADE_VIEW: u64 = 0x2e8;
}

/// Voice language: the hook site `options.voiceWritten` (replace `bl f_80a9d1c0`, x30 set), the voice resource's
/// question "was the Voice Language option written?" (x0 GameDataMgr, x1 the option's hash; the answer in x0 bit 0),
/// asked once an update.
pub mod voice {
    /// GameDataMgr.
    pub const MGR_REG: usize = 0;
    /// The flag asked about.
    pub const HASH_REG: usize = 1;
    /// The answer (its bit 0).
    pub const ANSWER_REG: usize = 0;
    /// `OptionData.VoiceLanguage`'s hash (MurmurHash3), an Enum flag.
    pub const VOICE_OPTION: u32 = 0xa2dc_dc9d;
}

/// Discord's status: the flags it reads (by their MurmurHash3).
pub mod discord {
    /// `Sequence_CurrentBanc`: the map's name (String64). (also layout::state)
    pub const CURRENT_MAP: u32 = 0x1d61_89da;
    /// `Sequence_IsLoadingBanc` (Bool). (also layout::state)
    pub const LOADING: u32 = 0xef2b_60c2;
    /// `Sequence_IsChildhood` (Bool). (also layout::state)
    pub const CHILD: u32 = 0xcea2_20d3;
    /// `PlayerStatus.Life` (Int, quarter hearts). (also layout::player)
    pub const LIFE: u32 = 0x31ab_5580;
    /// `PlayerStatus.MaxLife` (Int). (also layout::player)
    pub const MAX_LIFE: u32 = 0xfbe0_1da1;
    /// `PlayerStatus.CurrentRupee` (Int). (also layout::player)
    pub const RUPEES: u32 = 0xa779_21d7;
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_flag_hashes_are_their_names() {
        use crate::flags::hash;
        assert_eq!(hash(b"OptionData.VoiceLanguage"), voice::VOICE_OPTION);
        assert_eq!(hash(b"PlayerStatus.Life"), discord::LIFE);
    }

    #[test]
    fn the_builds_addresses_agree() {
        assert_eq!(shadows::FIT_MAIN + 0x4b8_a0a8, shadows::SUN_SHADOW_VTABLE, "the sun's shadow object, both ways");
        assert_eq!(wide::HUD_PROJECTION, 0x1c0);
        assert_eq!(wide::REC_UV.len(), 6, "at most 6 textures a record");
    }
}
