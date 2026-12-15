#include "yoshi_texture_bounds.h"
#include <cstdlib>
#include <iostream>
#include <limits>

int main() {
    using yoshi::graphics::clamp_sprite_tile_axis;
    auto check = [](bool result, const char* message) {
        if (!result) { std::cerr << message << '\n'; std::exit(1); }
    };
    // Two rotated strips from the castle flyaway share their last/first
    // corners. Reconstruct their positions as RT64 does in a rect viewport.
    using yoshi::graphics::sprite_quad_bounds;
    auto project = [](const int32_t axis[4], int i) {
        const auto [lo, hi] = sprite_quad_bounds(axis);
        const float ndc = float(axis[i] - lo) * (2.0f / float(hi - lo)) - 1.0f;
        const int left = (lo + 3) >> 2, right = (hi + 3) >> 2;
        return left + (ndc + 1.0f) * 0.5f * (right - left);
    };
    const int32_t upperX[] = {470, 197, 484, 211}, lowerX[] = {484, 211, 498, 225};
    const int32_t upperY[] = {951, 922, 817, 788}, lowerY[] = {817, 788, 682, 653};
    for (int i = 0; i < 2; ++i) {
        check(std::abs(project(upperX, i + 2) - project(lowerX, i)) < 0.0001f, "Rotated strips must meet in X");
        check(std::abs(project(upperY, i + 2) - project(lowerY, i)) < 0.0001f, "Rotated strips must meet in Y");
    }
    const int32_t offscreen[] = {-9, -2, 0, 4}, tiny[] = {1, 2, 1, 2}, flat[] = {3, 3, 3, 3};
    check(sprite_quad_bounds(offscreen) == std::make_pair(-12, 4), "Round negative edges outward");
    check(sprite_quad_bounds(tiny) == std::make_pair(0, 4), "Preserve a subpixel quad");
    check(sprite_quad_bounds(flat) == std::make_pair(3, 3), "Do not expand a degenerate quad");

    check(clamp_sprite_tile_axis(0, 42, 1, 0, 164, 6, 1), "42-row strip must clamp before unused TMEM");
    check(clamp_sprite_tile_axis(0, 96, 1, 0, 380, 7, 1), "96-column panel must clamp");
    check(clamp_sprite_tile_axis(0, 84, .5f, 0, 164, 6, 1), "tile shifts must be applied");
    check(clamp_sprite_tile_axis(4, 46, 1, 16, 180, 6, 1), "offset tile must use its own bounds");
    check(!clamp_sprite_tile_axis(-1, 42, 1, 0, 164, 6, 1), "negative mirrored coordinates must remain mirrored");
    check(!clamp_sprite_tile_axis(0, 84, 1, 0, 164, 6, 1), "intentional repetition must remain intact");
    check(!clamp_sprite_tile_axis(0, 64, 1, 0, 252, 6, 1), "full power-of-two texture needs no correction");
    check(!clamp_sprite_tile_axis(0, 42, 1, 0, 164, 6, 0), "ordinary wrapping is outside this fix");
    check(!clamp_sprite_tile_axis(0, 42, 1, 0, 164, 6, 2), "existing clamp must remain unchanged");
    check(!clamp_sprite_tile_axis(0, 42, 1, 0, 164, 0, 1), "unmasked tile needs no correction");
    check(!clamp_sprite_tile_axis(4, 20, 1, 0, 164, 6, 1), "partial texture mapping is outside this fix");
    check(!clamp_sprite_tile_axis(INT32_MAX, INT32_MIN, 1, 0, 164, 6, 1), "unknown UV bounds must remain unchanged");
    check(!clamp_sprite_tile_axis(0, 42, std::numeric_limits<float>::infinity(), 0, 164, 6, 1), "invalid shift must remain unchanged");
    std::cout << "Sprite alignment, texture edge and intentional wrapping checks passed\n";
}
