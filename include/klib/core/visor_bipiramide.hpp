#pragma once
#include "raylib.h"
#include "vorcore.hpp"
#include <array>
#include <cmath>
#include <string>

namespace klib::ui {

inline void dibujarBipiramide3D(const VorticeDato<std::string>& nucleo, Camera3D& camara) {
    const float radioEcuador = 1.75f;
    const float alturaPolo = 2.2f;

    const std::array<Vector3, 6> pos = {{
        { 0.0f,  alturaPolo, 0.0f },                                                  // 0: Constructor (+Z)
        { 0.0f,  0.0f,       0.0f },                                                  // 1: Nuller (0,0,0)
        { radioEcuador * std::cos(0.0f),    0.0f, radioEcuador * std::sin(0.0f) },    // 2: Setter (V1)
        { radioEcuador * std::cos(2.0944f), 0.0f, radioEcuador * std::sin(2.0944f) }, // 3: Aduana (V2)
        { radioEcuador * std::cos(4.1888f), 0.0f, radioEcuador * std::sin(4.1888f) }, // 4: Getter (V3)
        { 0.0f, -alturaPolo, 0.0f }                                                   // 5: Destructor (-Z)
    }};

    const char* nombres[6] = {
        "CONSTRUCTOR (+Z)", "NULLER (0,0,0)", "SETTER (IN)",
        "ADUANA (FORM+VAL)", "GETTER (OUT)", "DESTRUCTOR (-Z)"
    };

    const auto& tel = nucleo.telemetriaTablero();
    NodoBipiramide actual = nucleo.nodoActual();

    std::array<bool, 6> activos = {
        actual == NodoBipiramide::Constructor,
        actual == NodoBipiramide::Nuller || !nucleo.esValido(),
        (tel[0] + tel[1] + tel[2] + tel[3]) > 0 && nucleo.esValido(),
        nucleo.esValido(),
        (tel[5] + tel[6] + tel[7] + tel[8]) > 0 && nucleo.esValido(),
        actual == NodoBipiramide::Destructor
    };

    BeginMode3D(camara);
    DrawGrid(10, 1.0f);

    Color base = Color{ 71, 85, 105, 180 };
    for (int i = 2; i <= 4; ++i) {
        int sig = (i == 4) ? 2 : (i + 1);
        DrawLine3D(pos[0], pos[i], (activos[0] || activos[i]) ? SKYBLUE : base);
        DrawLine3D(pos[5], pos[i], (activos[5] || activos[i]) ? ORANGE : base);
        DrawLine3D(pos[i], pos[sig], (activos[i] && activos[sig]) ? GREEN : base);
        DrawLine3D(pos[1], pos[i], activos[1] ? YELLOW : Color{ 51, 65, 85, 110 });
    }
    DrawLine3D(pos[0], pos[1], activos[0] ? SKYBLUE : base);
    DrawLine3D(pos[1], pos[5], activos[5] ? ORANGE : base);

    const Color paleta[6] = { SKYBLUE, YELLOW, LIME, VIOLET, GOLD, RED };
    for (int i = 0; i < 6; ++i) {
        float r = (i == 1) ? 0.25f : 0.21f;
        DrawSphere(pos[i], activos[i] ? r * 1.25f : r, activos[i] ? paleta[i] : Color{ 51, 65, 85, 255 });
        if (activos[i]) DrawSphereWires(pos[i], r * 1.45f, 12, 12, WHITE);
    }
    EndMode3D();

    for (int i = 0; i < 6; ++i) {
        Vector2 p2d = GetWorldToScreen(pos[i], camara);
        DrawText(nombres[i], static_cast<int>(p2d.x) + 12, static_cast<int>(p2d.y) - 8, 13,
                 activos[i] ? WHITE : Color{ 148, 163, 184, 200 });
    }
}

} // namespace klib::ui

