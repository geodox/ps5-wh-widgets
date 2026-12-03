/* The game running on the console (see game.c). */
#ifndef WH_GAME_H
#define WH_GAME_H
#include <stddef.h>

/* {"running":false} or {"running":true,"titleId":"PPSA01325","name":"..."}
 * (name "" when the app's metadata has none). Cached for 2 s. */
void wh_game_json(char *out, size_t cap);

#endif
