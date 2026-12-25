// When the key that shows and hides the marks counts (no SDK, so the tests build it).
#pragma once

namespace WaystoneHelper {

// Does the player type into a text field of POEFixer, so that a key that is down is no hotkey?
// `fieldActive` (ImGui has an active text field) alone does not say it: a field of the separate menu window
// stays active when the player clicks back into the game, and then the keys are the game's.
inline bool TypingBlocksHotkey(bool fieldActive, bool gameWindowInFront) { return fieldActive && !gameWindowInFront; }

}  // namespace WaystoneHelper
