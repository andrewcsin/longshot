/* (longshot) A controller's battery, and when the player is told of it (host/pad_battery.c keeps the notices;
   host/pad_sdl.c reports SDL's pads to it, host/nn_hid.c XInput's when SDL is not there).

   The game never asks for a controller's battery. On the console the system does that part: it shows its own
   low-battery notice over the game, and a controller that goes away brings up the system's controller screen. Here
   nothing stood in for the system, so a pad whose battery ran out just stopped answering, with nothing on screen.

   A reading is where the pad's power comes from and how full its battery is, as far as the pad's driver says:

   - SDL3 gives a percentage, but only some of them are measured. Sony's pads count in tenths (5, 15, ... 95). SDL's
     Xbox drivers turn the pad's four levels into 10, 40, 70 and 100, and its Switch driver the pad's five into 0, 25,
     50, 75 and 100. So where "low" and "very low" lie depends on the pad's family (pad_battery_cutoffs), and a number
     is shown to the player only where it is a measurement (pad_battery_number);
   - SDL2 and XInput give one of four steps (empty, low, medium, full) and no number: empty is very low, low is low.

   The player is told twice as a battery falls, once at low and once at very low, and again only after the battery was
   clearly above low again or the pad was plugged in for a while (a cable knocked for a moment does not repeat it). No
   warning while the pad is plugged in. A reading that says nothing (a pad over Bluetooth has none at first) keeps what
   was known.

   Pure (no state of its own, no SDL): tests/test_pad_battery.py compiles it. */
#pragma once

enum { PAD_POWER_UNKNOWN, PAD_POWER_BATTERY, PAD_POWER_CHARGING, PAD_POWER_WIRED };
enum { PAD_FAMILY_OTHER, PAD_FAMILY_SONY, PAD_FAMILY_XBOX, PAD_FAMILY_SWITCH };
typedef struct {
    int power;     /* PAD_POWER_* */
    int percent;   /* 0..100 as the driver says it; -1 when it gives none */
    int step;      /* SDL2's and XInput's: 0 empty, 1 low, 2 medium, 3 full; -1 for a reading with no step */
} PadBattery;

enum { PAD_BATTERY_OK, PAD_BATTERY_LOW, PAD_BATTERY_CRITICAL };
#define PAD_BATTERY_REARM_MARGIN 5    /* (percent above the low line before "low" is told again: a wavering reading says it once) */
#define PAD_BATTERY_PLUGGED_READS 5   /* (readings in a row on a cable or a charger before the warnings are armed again) */

/* The family of a pad by what SDL calls it: SDL3's SDL_GetGamepadType (2 and 3 Xbox, 4 to 6 PlayStation, 7 to 10
   Switch Pro and Joy-Con) or SDL2's SDL_GameControllerGetType (1 and 2 Xbox; 3, 4 and 7 PlayStation; 5 and 11 to 13
   Switch) */
static inline int pad_battery_family(int sdl_version, int type) {
    if (sdl_version == 3)
        return type == 2 || type == 3 ? PAD_FAMILY_XBOX : type >= 4 && type <= 6 ? PAD_FAMILY_SONY
             : type >= 7 && type <= 10 ? PAD_FAMILY_SWITCH : PAD_FAMILY_OTHER;
    if (sdl_version == 2)
        return type == 1 || type == 2 ? PAD_FAMILY_XBOX : type == 3 || type == 4 || type == 7 ? PAD_FAMILY_SONY
             : type == 5 || (type >= 11 && type <= 13) ? PAD_FAMILY_SWITCH : PAD_FAMILY_OTHER;
    return PAD_FAMILY_OTHER;
}

/* SDL3's SDL_GetGamepadPowerInfo: its SDL_PowerState (-1 error, 0 unknown, 1 on battery, 2 no battery, 3 charging,
   4 charged) and percent (-1 when it has none) */
static inline PadBattery pad_battery_sdl3(int state, int percent) {
    PadBattery b = {PAD_POWER_UNKNOWN, percent >= 0 && percent <= 100 ? percent : -1, -1};
    if (state == 1) b.power = PAD_POWER_BATTERY;
    else if (state == 3 || state == 4) b.power = PAD_POWER_CHARGING;
    else if (state == 2) b.power = PAD_POWER_WIRED, b.percent = -1;
    else b.percent = -1;
    return b;
}

/* A step of four, on its battery; anything else is no reading */
static inline PadBattery pad_battery_step(int step) {
    const int known = step >= 0 && step <= 3;
    const PadBattery b = {known ? PAD_POWER_BATTERY : PAD_POWER_UNKNOWN, -1, known ? step : -1};
    return b;
}

/* SDL2's SDL_JoystickCurrentPowerLevel: its SDL_JoystickPowerLevel (-1 unknown, 0 empty to 3 full, 4 wired) */
static inline PadBattery pad_battery_sdl2(int level) {
    if (level == 4) {
        const PadBattery wired = {PAD_POWER_WIRED, -1, -1};
        return wired;
    }
    return pad_battery_step(level);
}

/* XInput's XINPUT_BATTERY_INFORMATION: BatteryType (0 disconnected, 1 wired, 2 alkaline, 3 NiMH, 0xFF unknown) and
   BatteryLevel (0 empty to 3 full, which means something only for the two battery types) */
static inline PadBattery pad_battery_xinput(int type, int level) {
    if (type == 1) {
        const PadBattery wired = {PAD_POWER_WIRED, -1, -1};
        return wired;
    }
    return pad_battery_step(type == 2 || type == 3 ? level : -1);
}

/* Where low and very low lie for a family's percentages: at and under these. Xbox: SDL's 40 is the pad's "low" level
   and 10 its "empty"; Switch: 25 is the last level before 0 */
static inline void pad_battery_cutoffs(int family, int *low, int *critical) {
    *low = family == PAD_FAMILY_XBOX ? 40 : family == PAD_FAMILY_SWITCH ? 25 : 20;
    *critical = family == PAD_FAMILY_SWITCH ? 0 : 10;
}

/* How low a reading is: only a pad on its battery with a known level is ever low */
static inline int pad_battery_stage(PadBattery b, int family) {
    int low, critical;
    if (b.power != PAD_POWER_BATTERY) return PAD_BATTERY_OK;
    if (b.step >= 0) return b.step == 0 ? PAD_BATTERY_CRITICAL : b.step == 1 ? PAD_BATTERY_LOW : PAD_BATTERY_OK;
    if (b.percent < 0) return PAD_BATTERY_OK;
    pad_battery_cutoffs(family, &low, &critical);
    return b.percent <= critical ? PAD_BATTERY_CRITICAL : b.percent <= low ? PAD_BATTERY_LOW : PAD_BATTERY_OK;
}

/* The percentage to show the player, -1 for none: only a measured one. Xbox and Switch pads' are their few levels
   written as numbers, and a step has none */
static inline int pad_battery_number(PadBattery b, int family) {
    if (b.power != PAD_POWER_BATTERY && b.power != PAD_POWER_CHARGING) return -1;
    if (b.step >= 0 || family == PAD_FAMILY_XBOX || family == PAD_FAMILY_SWITCH) return -1;
    return b.percent;
}

/* One pad's: the last reading that said something, the lowest stage the player was told of since the warnings were
   last armed, and how many readings in a row it has been plugged in. All zero for a pad just opened */
typedef struct {
    PadBattery last;
    int told, plugged;
} PadBatteryWatch;

/* A reading taken. What to tell the player now: PAD_BATTERY_LOW or PAD_BATTERY_CRITICAL, each once as the battery
   falls (a pad that connects already low is told at once); 0 nothing */
static inline int pad_battery_tell(PadBatteryWatch *w, PadBattery b, int family) {
    if (b.power == PAD_POWER_UNKNOWN) return 0;
    w->last = b;
    if (b.power != PAD_POWER_BATTERY) {   /* (plugged in: nothing to warn of, and armed again once it has stayed so) */
        if (w->plugged < PAD_BATTERY_PLUGGED_READS && ++w->plugged == PAD_BATTERY_PLUGGED_READS) w->told = PAD_BATTERY_OK;
        return 0;
    }
    w->plugged = 0;
    {   /* (clearly above low again: armed again) */
        int low, critical;
        pad_battery_cutoffs(family, &low, &critical);
        if (b.step >= 2 || (b.step < 0 && b.percent > low + PAD_BATTERY_REARM_MARGIN)) w->told = PAD_BATTERY_OK;
    }
    const int stage = pad_battery_stage(b, family);
    if (stage <= w->told) return 0;
    w->told = stage;
    return stage;
}

/* A pad that went away: whether its battery was low when it did (it was on its battery, and that was low) */
static inline int pad_battery_gone_low(const PadBatteryWatch *w, int family) {
    return pad_battery_stage(w->last, family) != PAD_BATTERY_OK;
}

/* ---- what the readers tell host/pad_battery.c (it decides the rest): a pad by its reader and its slot there ---- */
enum { PAD_READER_SDL, PAD_READER_XINPUT, PAD_READERS };
int hos_pad_notice_on(void);   /* 0 with HOS_PAD_NOTICE off: nothing need be read */
void hos_pad_opened(int reader, int slot, const char *name, int family, int at_start, int quiet);
void hos_pad_power(int reader, int slot, PadBattery reading);
void hos_pad_quiet(int reader, int slot, int quiet);   /* its coming and going is not said, only its battery */
void hos_pad_closed(int reader, int slot);
