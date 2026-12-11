#include <raylib.h>
#include <array>
#include <string>
#include "klib/sys/vortice.hpp"

Vector3 toRaylib(const klib::R3& v) {
    return Vector3{
        static_cast<float>(v.x().value()),
        static_cast<float>(v.z().value()),
        static_cast<float>(v.y().value())
    };
}

int main() {
    klib::VorticeDato<std::string> vortice;
    auto coords = klib::VorticeDato<std::string>::geometriaOctaedro(2.5);

    const std::array<const char*, 9> etiquetas = {
        "0: Constructor (Polo N)", "1: Digitor", "2: Lector",
        "3: Eq. Norte", "4: Eq. Sur", "5: Visor",
        "6: Impresor", "7: Nuller (Centro)", "8: Destructor (Polo S)"
    };

    InitWindow(1024, 768, "klib::VorticeDato - Octaedro de Estados 3D");
    SetTargetFPS(30);

    Camera3D camera{};
    camera.position   = Vector3{ 6.0f, 5.0f, 6.0f };
    camera.target     = Vector3{ 0.0f, 0.0f, 0.0f };
    camera.up         = Vector3{ 0.0f, 1.0f, 0.0f };
    camera.fovy       = 45.0f;
    camera.projection = CAMERA_PERSPECTIVE;

    while (!WindowShouldClose()) {
        if (IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) {
            UpdateCamera(&camera, CAMERA_FREE);
        }

        // Controles interactivos por teclado para disparar estados del Vórtice
        if (IsKeyPressed(KEY_ONE))   { vortice.apagarTodo(); vortice.constructor(); }
        if (IsKeyPressed(KEY_TWO))   { vortice.apagarTodo(); vortice.asignar("Raspi5_KLIB"); }
        if (IsKeyPressed(KEY_THREE)) { vortice.visor(); }
        if (IsKeyPressed(KEY_FOUR))  { vortice.impresor("/tmp/vortice_out.txt"); }
        if (IsKeyPressed(KEY_FIVE))  { vortice.apagarTodo(); vortice.nuller(); }
        if (IsKeyPressed(KEY_SIX))   { vortice.apagarTodo(); vortice.destructor(); }

        BeginDrawing();
        ClearBackground(Color{ 18, 20, 28, 255 });

        BeginMode3D(camera);
            DrawGrid(12, 1.0f);

            // Aristas estructurales desde el Centro (7) y Polos (0, 8) hacia el ecuador
            for (std::size_t i = 1; i <= 6; ++i) {
                DrawLine3D(toRaylib(coords[0]), toRaylib(coords[i]), DARKGRAY);
                DrawLine3D(toRaylib(coords[8]), toRaylib(coords[i]), DARKGRAY);
                DrawLine3D(toRaylib(coords[7]), toRaylib(coords[i]), Color{ 50, 60, 80, 255 });
            }

            // Dibuja los 9 nodos: encendidos en dorado/cian, apagados en gris oscuro
            for (std::size_t i = 0; i < 9; ++i) {
                bool activo = vortice.estaActivo(i);
                Color c = activo ? (i == 7 ? ORANGE : SKYBLUE) : Color{ 70, 75, 90, 255 };
                float r = activo ? 0.28f : 0.16f;
                DrawSphere(toRaylib(coords[i]), r, c);
            }
        EndMode3D();

        DrawText("Teclas: [1] Constructor  [2] Asignar  [3] Visor  [4] Impresor  [5] Nuller  [6] Destructor", 20, 20, 17, RAYWHITE);
        for (std::size_t i = 0; i < 9; ++i) {
            Color tc = vortice.estaActivo(i) ? GREEN : GRAY;
            DrawText(etiquetas[i], 20, 55 + static_cast<int>(i) * 22, 16, tc);
        }

        EndDrawing();
    }

    CloseWindow();
    return 0;
}
