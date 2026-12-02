/* Windows-only helpers shared by the CLI and the GUI. */
#ifndef EM4P_WIN_H
#define EM4P_WIN_H

#include <stddef.h>
#include <stdint.h>

/* The borderless dinput8.dll embedded as a resource in em4p. */
int em4p_embedded_dll(const uint8_t **data, size_t *size);

/* The DRM-free EM4 Deluxe executable (em4s.st) embedded in em4p. */
int em4p_embedded_em4s(const uint8_t **data, size_t *size);

/* Current resolution of the primary monitor in real pixels (not DPI scaled). */
int em4p_screen_size(int *width, int *height);

/* 1 if the primary monitor supports this resolution at 32 bits per pixel. */
int em4p_mode_supported(int width, int height);

#endif
