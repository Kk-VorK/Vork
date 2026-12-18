#include "raylib.h"
#include "klib/core/vorcore.hpp"
#include "klib/core/visor_bipiramide.hpp"
#include "klib/core/visor_tablero.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

using namespace klib;

static std::string sanitizar(std::string s) {
    auto ini = std::find_if_not(s.begin(), s.end(), [](unsigned char c) { return std::isspace(c); });
    auto fin = std::find_if_not(s.rbegin(), s.rend(), [](unsigned char c) { return std::isspace(c); }).base();
    s = (ini < fin) ? std::string(ini, fin) : std::string{};
    if (!s.empty()) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    }
    return s;
}

int main() {
    const int ancho = 1100, alto = 700;
    InitWindow(ancho, alto, "VorCore 3D - Bipiramide y Macro-Tablero 3x3");
    SetTargetFPS(60);

    VorticeDato<std::string> nucleo;
    Camera3D camara{ { 4.2f, 2.8f, 4.2f }, { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, 45.0f, CAMERA_PERSPECTIVE };

    std::string entrada, mensaje = "Escribe texto y pulsa ENTER", salida = "---";
    float angulo = 0.0f;
    bool girar = true;

    while (!WindowShouldClose()) {
        int tecla = GetCharPressed();
        while (tecla > 0) {
            if (tecla >= 32 && tecla <= 125 && entrada.size() < 28) entrada.push_back(static_cast<char>(tecla));
            tecla = GetCharPressed();
        }
        if (IsKeyPressed(KEY_BACKSPACE) && !entrada.empty()) entrada.pop_back();

        if (IsKeyPressed(KEY_ENTER) && !entrada.empty()) {
            std::string limpio = sanitizar(entrada);
            mensaje = (limpio.size() >= 2 && nucleo.setter(limpio, PuertoEntrada::Digitor))
                ? "[SET + ADUANA] Dato validado y cifrado en RAM."
                : (nucleo.anulacionNucleo(), "[ADUANA] Rechazado (min 2 letras).");
            entrada.clear();
        }
        if (IsKeyPressed(KEY_F2)) {
            std::string tmp;
            mensaje = nucleo.getter(tmp, PuertoSalida::Visor) ? (salida = tmp, "[GET] Descifrado en Visor.") : "[GET] Vacio.";
        }
        if (IsKeyPressed(KEY_F4)) { nucleo.anulacionNucleo(); salida = "---"; mensaje = "[NULLER] RAM limpia."; }
        if (IsKeyPressed(KEY_DELETE)) { nucleo.destructorSeguro(); salida = "---"; mensaje = "[DESTRUCTOR] Liberado."; }
        if (IsKeyPressed(KEY_SPACE)) girar = !girar;

        if (girar) {
            angulo += 0.45f * GetFrameTime();
            camara.position.x = 4.6f * std::cos(angulo);
            camara.position.z = 4.6f * std::sin(angulo);
        }

        BeginDrawing();
        ClearBackground(Color{ 15, 23, 42, 255 });

        ui::dibujarBipiramide3D(nucleo, camara);
        ui::dibujarTablero3x3(nucleo, salida, ancho, alto);

        DrawRectangle(15, alto - 110, ancho - 360, 95, Color{ 30, 41, 59, 235 });
        DrawText(("DIGITOR > " + entrada + "_").c_str(), 28, alto - 96, 16, WHITE);
        DrawText("[ENTER] Set  [F2] Get  [F4] Nuller  [SUPR] Destructor  [ESPACIO] Giro", 28, alto - 62, 12, LIGHTGRAY);
        DrawText(mensaje.c_str(), 28, alto - 38, 13, YELLOW);
        EndDrawing();
    }
    CloseWindow();
    return 0;
}
