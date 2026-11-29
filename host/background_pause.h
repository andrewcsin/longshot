/* (longshot) Pause in background (host/background_pause.c): the game held while its window is behind another one or
   minimised, when the Insert menu's row asks for it */
#ifndef LONGSHOT_BACKGROUND_PAUSE_H
#define LONGSHOT_BACKGROUND_PAUSE_H

/* The game's main thread, at the start of each frame (host/nn_vi.c hos_vi_native_acquire): returns at once while the game
   is in front; held here while it is not and the row is on */
void hos_background_pause_point(void);
/* 1 while the game is held (the audio renderer's mixer, host/nn_audio.c) */
int hos_background_paused(void);
/* Waits at most ms for the game to go on; 1 when it has */
int hos_background_pause_wait(unsigned ms);
/* The window's focus or its minimised state changed (host/display.c, host/posix/display_sdl.c): a held game looks again */
void hos_background_focus_changed(void);
/* 1 while the game's window is minimised (host/display.c; 0 where it is not known: host/posix/display_sdl.c) */
int hos_window_minimized(void);

#endif
