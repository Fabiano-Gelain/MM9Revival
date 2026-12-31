#pragma once

#include <string>

// The game's factory mouse speed is about four times too fast (D598, D600). Call before the engine reads its config.
namespace mm9r::mouse_speed {

void apply(const std::wstring& game_dir);

}  // namespace mm9r::mouse_speed
