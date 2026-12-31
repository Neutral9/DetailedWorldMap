#pragma once

// The map itself: a menu of ours in the place of the game's MapMenu, wherever the game opens that (the map key, the tween
// menu, the journal) - and the progress bar while the world is built.
namespace WorldMap
{
    void Install();   // the journal's hook
    void Register();  // the game's data loaded: the menus, the keys
    void OnGameLoaded();
    void ShowProgress();  // any thread: the bar up, until the world is made
    void LandsChanged();  // the setting, or the land the character is in
    void WorldChanged();  // any thread: none of the pictures drawn so far is of it
}
