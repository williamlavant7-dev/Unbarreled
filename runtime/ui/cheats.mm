// The in-game menu's Cheats tab (menu.mm). The switches are settings (g_settings.cheat_*, kept in unbarreled.ini);
// runtime/hle/cheats.c applies them to the game once a frame.
#include "imgui.h"
#include "i18n.h"
#include "option_rows.h"

extern "C" {
#include "../settings.h"
#include "../hle/rambi_levels.h"
extern bool g_cheat_unlock_mirror;  // runtime/hle/cheats.c
extern bool g_cheat_give_orbs;
}

// true: Restart game to apply chosen (in game, Always Rambi switched: the levels get Rambi as the game starts)
extern "C" bool cheats_draw(float scale, bool in_game) {
    bool restart = false;
    opt_begin("##cheats", scale);
    opt_section("Player");
    opt_toggle("Invincible", &g_settings.cheat_invincible, false,
               "Enemies and hazards don't take your hearts. Falling off the level still costs a balloon.");
    opt_toggle("Infinite lives", &g_settings.cheat_lives, false, "Red balloons stay at 99.");
    opt_toggle("Infinite banana coins", &g_settings.cheat_coins, false, "Banana coins stay at the most you can carry.");
    opt_toggle("Infinite Cranky items", &g_settings.cheat_items, false,
               "Items from Cranky's shop stay at the most you can carry.");
    opt_toggle("Infinite crash guard", &g_settings.cheat_crash_guard, false,
               "Mine carts and rockets survive crashes, without buying a crash guard.");
    opt_toggle("Diddy any time", &g_settings.cheat_diddy, false, "The DK Barrel button calls Diddy whenever he's gone.");
    opt_toggle("Always Rambi (experimental)", &g_settings.cheat_rambi, false,
               "DK rides Rambi in every level and gets him back after a hit. Grab hops off. Some spots may not work "
               "with him yet.");
    if (in_game && g_settings.cheat_rambi != rambi_levels_on()) {
        opt_button_next();
        restart = opt_action("Restart game to apply", "",
                             "Rambi is added to the levels as the game starts. Progress since your last save is lost.");
    }
    opt_toggle("Super Kong look", &g_settings.cheat_super, false,
               "DK and Diddy are silver like Super Kong, from the next level. Only the look changes.");
    static const int speeds[] = {50, 75, 100, 150, 200};
    static const char *const speed_names[] = {"50%", "75%", "100%", "150%", "200%"};
    int speed = 2;
    for (int i = 0; i < 5; i++)
        if (g_settings.cheat_speed == speeds[i]) speed = i;
    if (opt_choice("Game speed", &speed, speed_names, 5, 2, "Slow motion or fast forward.", false))
        g_settings.cheat_speed = speeds[speed];
    opt_section("Unlocks");
    opt_toggle("All extras", &g_settings.cheat_extras, false,
               "Every concept art, music track, diorama and movie. Off locks them again.");
    opt_toggle("All levels", &g_settings.cheat_levels, false,
               "Every world and level on the map is open, secret ones too, with the paths to them.");
    if (opt_button("Unlock Mirror Mode", "Levels you've beaten offer Mirror Mode. This is saved."))
        g_cheat_unlock_mirror = true;
    if (opt_button("Give all Rare Orbs", "All 8 Rare Orbs, so the Golden Temple opens. This is saved."))
        g_cheat_give_orbs = true;
    opt_end();
    return restart;
}
