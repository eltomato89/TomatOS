/* TomatOS - VGA graphics, mode 13h
*  Desc: 320x200 at 256 colours, switched by programming the registers
*        directly -- there is no BIOS to call from protected mode.
*
*  The framebuffer lives at physical 0xA0000, one byte per pixel, and is
*  reached through the direct mapping like any other memory mapped hardware.
*  A pixel is simply framebuffer[y * 320 + x], which is what makes this mode
*  the pleasant one to start with: no planes, no bit shifting, no bank
*  switching.
*
*  Switching back to text mode is the part that needs care. The text mode
*  font lives in plane 2 of the same video memory the graphics mode uses as
*  its framebuffer, so drawing destroys it. vga_set_mode() saves the glyphs
*  before leaving text mode and restores them on the way back -- without
*  that, the console returns to a screen full of blanks.
*/
#ifndef __VGA_H
#define __VGA_H

#include "typedefs.h"

#define VGA_WIDTH        320
#define VGA_HEIGHT       200
#define VGA_PIXELS       (VGA_WIDTH * VGA_HEIGHT)
#define VGA_FB_PHYS      0xA0000

#define VGA_MODE_TEXT      0    /* mode 3, 80x25 characters */
#define VGA_MODE_GRAPHICS  1    /* mode 13h, 320x200x256    */

/* Switches modes. Returns 0 on success. Setting the mode already in effect
*  is a no-op, so it is safe to call repeatedly. */
extern int vga_set_mode(int mode);

extern int vga_mode(void);

/* Start of the framebuffer, or 0 outside graphics mode. */
extern uint8_t *vga_framebuffer(void);

/* Sets one of the 256 palette entries. The DAC takes six bits per channel,
*  so components run 0..63, not 0..255. */
extern void vga_palette(uint8_t index, uint8_t r, uint8_t g, uint8_t b);

/* The drawing routines (vgadraw.c) and their 8x8 font went with the
*  kernel shell's "gfx" demo in v0.9; /BIN/GFX.ELF draws on the framebuffer
*  instead (docs/commands.md). */

#endif
