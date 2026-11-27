/* Generic local achievements store, unlock state, progress tracking, toast queue, and atomic JSON persistence.
   Game-specific definitions and evaluation live in game/oot_achievements.c. */
#ifndef LONGSHOT_GAME_ACHIEVEMENTS_H
#define LONGSHOT_GAME_ACHIEVEMENTS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef LONGSHOT_GAME_ACHIEVEMENT_TYPES
#define LONGSHOT_GAME_ACHIEVEMENT_TYPES
enum GameAchievementCategory {
    GAME_ACH_STORY = 0,
    GAME_ACH_DUNGEONS,
    GAME_ACH_COLLECTIBLES,
    GAME_ACH_EQUIPMENT,
    GAME_ACH_MINIGAMES,
    GAME_ACH_CHALLENGES,
    GAME_ACH_CATEGORY_COUNT
};
enum GameAchievementPauseReason {
    GAME_ACH_ACTIVE = 0,
    GAME_ACH_PAUSED_CHEAT_ACTIVE = 1,
    GAME_ACH_PAUSED_SESSION_TAINTED = 2
};
typedef struct GameAchievementInfo {
    const char *id;
    const char *title;
    const char *description;
    int category;
    int points;
    int hidden;
    int unlocked;
    int64_t unlocked_at;
    int progress;
    int target;
} GameAchievementInfo;
typedef struct GameAchievementToast {
    char id[48];
    char title[64];
    char description[160];
    int points;
    int category;
} GameAchievementToast;

void game_achievements_init(void);
int game_achievements_summary(int *unlocked, int *total, int *points_earned, int *points_total, int *paused_reason);
int game_achievements_info(int index, GameAchievementInfo *out);
int game_achievements_poll_toast(GameAchievementToast *out);
int game_achievements_reset(void);
#endif

typedef struct AchievementDef {
    const char *id;
    const char *title;
    const char *description;
    int category;
    int points;
    int hidden;
    int target;   /* 1 for binary achievements; > 1 for cumulative/progressive achievements */
} AchievementDef;

void achievements_register(const AchievementDef *defs, int count);
void achievements_set_path(const char *path);
void achievements_load(const char *path);
int  achievements_save(const char *path);
void achievements_set_paused(int reason);
int  achievements_paused_reason(void);
int  achievements_is_unlocked(const char *id);
int  achievements_unlock(const char *id);
int  achievements_set_progress(const char *id, int value);
void achievements_reset_state(void);
int  achievements_clear_and_save(void);

#ifdef __cplusplus
}
#endif

#endif
