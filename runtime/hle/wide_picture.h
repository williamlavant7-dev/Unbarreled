// What a picture wider than 16:9 shows past the game's own edges (wide_picture.c)
#pragma once
#include <stdint.h>

enum { SEA_POINT_COUNT = 133, SEA_POINT_SIZE = 32 };  // the world map's sea, at SEA_POINTS in sharedassets3.assets
void wide_sea(uint8_t *points);
