/* Hearth – based on psp5 by 08Weber */
#ifndef BOOT_H
#define BOOT_H

#include "gfx.h"

/* Visar startskärmen (ca 3 s, valfri knapp hoppar över). Kräver gfx_init och sound_init.
 * Avbryts om *running blir 0. */
void boot_run(volatile int *running);

/* Hearth-loggan (vit med alfa, skapas första gången) och ritad 1:1 centrerad kring (cx, cy) */
Texture *logo_texture(void);
void logo_draw(float cx, float cy, u32 color);

#endif
