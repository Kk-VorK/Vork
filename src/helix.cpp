#include <raylib.h>
#include <cmath>
#include "klib/math/fields.hpp"

Vector3 toRaylib(const klib::R3& v) {
    return Vector3{
        static_cast<float>(v.x().value()),
        static_cast<float>(v.z().value()),
        static_cast<float>(v.y().value())
    };
}

int main() {
    klib::SpacetimeTrajectory<3> helix([](klib::Real t, klib::Tau tau) -> klib::R3 {
        double radius = 3.0;
        double pitch = 0.25;
        return klib::R3(
            radius * tau.cos().value(),
            radius * tau.sin().value(),
            pitch * t.value() - 4.0
        );
    });

    auto points = helix.sample(klib::Real(0.0), klib::Real(32.0), klib::Real(0.08), klib::Real(1.2));

    InitWindow(1024, 768, "klib::SpacetimeTrajectory - Helice 3D (R3 x T x Tau)");
    SetTargetFPS(30); // Más ligero y estable para VGA

    Camera3D camera{};
    camera.position   = Vector3{ 10.0f, 8.0f, 10.0f };
    camera.target     = Vector3{ 0.0f, 0.0f, 0.0f };
    camera.up         = Vector3{ 0.0f, 1.0f, 0.0f };
    camera.fovy       = 45.0f;
    camera.projection = CAMERA_PERSPECTIVE;

    std::size_t current_idx = 0;

    while (!WindowShouldClose()) {
        // Solo mueve la cámara si mantienes pulsado el botón derecho del ratón
        if (IsMouseButtonDown(MOUSE_BUTTON_RIGHT)) {
            UpdateCamera(&camera, CAMERA_FREE);
        }

        current_idx = (current_idx + 1) % points.size();

        BeginDrawing();
        ClearBackground(Color{ 18, 20, 28, 255 });

        BeginMode3D(camera);
            DrawGrid(16, 1.0f);

            for (std::size_t i = 1; i < points.size(); ++i) {
                double rad = points[i].tau.value().value();
                float hue = static_cast<float>(rad * (180.0 / 3.14159265) * 2.0);
                Color phase_color = ColorFromHSV(hue, 0.85f, 0.95f);
                DrawLine3D(toRaylib(points[i - 1].r), toRaylib(points[i].r), phase_color);
            }

            DrawSphere(toRaylib(points[current_idx].r), 0.22f, WHITE);
        EndMode3D();

        DrawText("Variedad R^3 x T x Tau | Clic derecho + WASD para mover camara", 20, 20, 18, RAYWHITE);
        DrawText(points[current_idx].toString().c_str(), 20, 50, 18, SKYBLUE);

        EndDrawing();
    }

    CloseWindow();
    return 0;
}
