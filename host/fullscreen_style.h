/* The fullscreen window's style on Windows (host/display.c set_fullscreen). Fullscreen is a borderless window the size of
   its monitor. Plain, the frame's style bits are taken off for it. With AMD's Windows driver (Adrenalin 26.11.2, RX 9070
   XT) the GPU's clock then rests at about half its speed in play (~1,600 MHz against ~3,070 in a window: 81 against 105
   frames a second in Castle Town's market at 5120x1440), whatever the present mode, the swapchain's exclusive mode or
   how Windows shows the frames. A fullscreen window that keeps frame style bits and gives the frame no area (the window
   procedure answers WM_NCCALCSIZE with the whole window as the client area) is the same picture, flipped the same way
   (PresentMon: "Hardware: Independent Flip", tearing allowed), and the clock stays up.
   HOS_FULLSCREEN_FRAMED: 0 (the default) plain; 1 the caption's bits stay (no sizing frame and no maximize box, so the
   Windows key's snap shortcuts leave the window alone, as they leave a plain one); 2 every frame bit stays.
   The rule alone, no windows.h: tests/test_fullscreen_monitor_platform.py runs it with set_fullscreen. */
#ifndef HOS_FULLSCREEN_STYLE_H
#define HOS_FULLSCREEN_STYLE_H

/* (WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX; WS_THICKFRAME | WS_MAXIMIZEBOX; WS_MAXIMIZE) */
#define HOS_FS_CAPTION_BITS 0x00CA0000L
#define HOS_FS_SIZING_BITS  0x00050000L
#define HOS_FS_MAXIMIZE_BIT 0x01000000L

/** HOS_FULLSCREEN_FRAMED's value as a mode: anything but 1 or 2 is 0, the plain window */
static inline int hos_fullscreen_framed_mode(const char *value) {
    if (!value || !value[0] || value[1]) return 0;
    return value[0] == '1' ? 1 : value[0] == '2' ? 2 : 0;
}

/** The style of the fullscreen window, from the window's style now (windowed, or fullscreen already: a move to another
    monitor) and the frame's bits (WS_OVERLAPPEDWINDOW). Framed, never maximized: a maximized window's frame is placed by
    Windows, off the monitor's edges. */
static inline long hos_fullscreen_style(long style, long frame_bits, int framed) {
    const long plain = style & ~frame_bits;
    if (framed == 1) return (plain | (frame_bits & HOS_FS_CAPTION_BITS)) & ~HOS_FS_MAXIMIZE_BIT;
    if (framed == 2) return (plain | frame_bits) & ~HOS_FS_MAXIMIZE_BIT;
    return plain;
}

/* The window property the framed fullscreen window carries while it is fullscreen, for whoever tells fullscreen by the
   window's style (the Insert menu's Fullscreen row, gpu/vk/vk_menu.cpp fullscreen_tick: no caption is fullscreen). */
#define HOS_FS_FRAMED_PROP "Longshot.FramedFullscreen"

/** Fullscreen as the Insert menu's row tells it: a window without a caption, or the framed fullscreen window */
static inline int hos_fullscreen_shown(long style, long caption_bits, int framed_prop) {
    return !(style & caption_bits) || framed_prop != 0;
}

/** Whether the window procedure gives the frame no area: only the framed fullscreen window */
static inline int hos_fullscreen_no_frame_area(int fullscreen, int framed) { return fullscreen && framed != 0; }

#endif
