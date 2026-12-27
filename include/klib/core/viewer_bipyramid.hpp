#pragma once
#include "raylib.h"
#include "vor.hpp"
#include <array>
#include <cmath>
#include <string>

namespace klib::ui {

inline void drawBipyramid3D(const VorData<std::string>& core, Camera3D& camera) {
    const float equator_radius = 1.75f;
    const float pole_height = 2.2f;

    const std::array<Vector3, 6> pos = {{
        { 0.0f,  pole_height, 0.0f },                                                  // 0: Constructor (+Z)
        { 0.0f,  0.0f,       0.0f },                                                  // 1: Nuller (0,0,0)
        { equator_radius * std::cos(0.0f),    0.0f, equator_radius * std::sin(0.0f) },    // 2: Setter (V1)
        { equator_radius * std::cos(2.0944f), 0.0f, equator_radius * std::sin(2.0944f) }, // 3: Customs (V2)
        { equator_radius * std::cos(4.1888f), 0.0f, equator_radius * std::sin(4.1888f) }, // 4: Getter (V3)
        { 0.0f, -pole_height, 0.0f }                                                   // 5: Destructor (-Z)
    }};

    const char* names[6] = {
        "CONSTRUCTOR (+Z)", "NULLER (0,0,0)", "SETTER (IN)",
        "CUSTOMS (FORM+VAL)", "GETTER (OUT)", "DESTRUCTOR (-Z)"
    };

    const auto& tel = core.boardTelemetry();
    BipyramidNode current = core.currentNode();

    std::array<bool, 6> active = {
        current == BipyramidNode::Constructor,
        current == BipyramidNode::Nuller || !core.isValid(),
        (tel[0] + tel[1] + tel[2] + tel[3]) > 0 && core.isValid(),
        core.isValid(),
        (tel[5] + tel[6] + tel[7] + tel[8]) > 0 && core.isValid(),
        current == BipyramidNode::Destructor
    };

    BeginMode3D(camera);
    DrawGrid(10, 1.0f);

    Color base = Color{ 71, 85, 105, 180 };
    for (int i = 2; i <= 4; ++i) {
        int next = (i == 4) ? 2 : (i + 1);
        DrawLine3D(pos[0], pos[i], (active[0] || active[i]) ? SKYBLUE : base);
        DrawLine3D(pos[5], pos[i], (active[5] || active[i]) ? ORANGE : base);
        DrawLine3D(pos[i], pos[next], (active[i] && active[next]) ? GREEN : base);
        DrawLine3D(pos[1], pos[i], active[1] ? YELLOW : Color{ 51, 65, 85, 110 });
    }
    DrawLine3D(pos[0], pos[1], active[0] ? SKYBLUE : base);
    DrawLine3D(pos[1], pos[5], active[5] ? ORANGE : base);

    const Color palette[6] = { SKYBLUE, YELLOW, LIME, VIOLET, GOLD, RED };
    for (int i = 0; i < 6; ++i) {
        float r = (i == 1) ? 0.25f : 0.21f;
        DrawSphere(pos[i], active[i] ? r * 1.25f : r, active[i] ? palette[i] : Color{ 51, 65, 85, 255 });
        if (active[i]) DrawSphereWires(pos[i], r * 1.45f, 12, 12, WHITE);
    }
    EndMode3D();

    for (int i = 0; i < 6; ++i) {
        Vector2 p2d = GetWorldToScreen(pos[i], camera);
        DrawText(names[i], static_cast<int>(p2d.x) + 12, static_cast<int>(p2d.y) - 8, 13,
                 active[i] ? WHITE : Color{ 148, 163, 184, 200 });
    }
}

} // namespace klib::ui

