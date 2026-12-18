/* Show the Welcome Hub on Home: the console lists it only when its row in each
 * user's icon table of the app database says visible = 1. */
#ifndef WH_ACTIVATE_H
#define WH_ACTIVATE_H

/* Make the hub visible for every user on the console and keep it that way.
 * Returns how many users' rows changed (Home shows them only after ShellUI
 * restarts), 0 when every user already had it, or -1 when the database could
 * not be updated (details in wh.log). */
int wh_hub_activate(void);

#endif
