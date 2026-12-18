#pragma once
#include "raylib.h"
#include "vorcore.hpp"
#include <string>

namespace klib::ui {

inline void dibujarTablero3x3(const VorticeDato<std::string>& nucleo,
                             const std::string& ultimoDatoLeido,
                             int anchoPantalla, int altoPantalla) {
    const char* etiquetas[9] = {
        "BIN-IN", "LECTOR", "PY-IN",
        "DIGITOR", "NUCLEO", "VISOR",
        "PY-OUT", "IMPRESOR", "AUDIT-OUT"
    };

    int panelX = anchoPantalla - 330;
    DrawRectangle(panelX - 15, 15, 330, altoPantalla - 30, Color{ 30, 41, 59, 235 });
    DrawRectangleLines(panelX - 15, 15, 330, altoPantalla - 30, Color{ 56, 189, 248, 180 });

    DrawText("MACRO-TABLERO 3x3 (I/O)", panelX, 30, 18, SKYBLUE);
    DrawText("1 = Activo | 0 = Inactivo", panelX, 54, 13, LIGHTGRAY);

    const auto& tel = nucleo.telemetriaTablero();
    int celdaTam = 88;
    int gridX = panelX + 10;
    int gridY = 85;

    for (int f = 0; f < 3; ++f) {
        for (int c = 0; c < 3; ++c) {
            int idx = f * 3 + c;
            int x = gridX + c * (celdaTam + 8);
            int y = gridY + f * (celdaTam + 8);
            bool bit = (idx == 4) ? nucleo.esValido() : (tel[idx] > 0 && nucleo.esValido());

            Color fondo = (idx == 4)
                ? (bit ? Color{ 14, 165, 233, 255 } : Color{ 51, 65, 85, 255 })
                : (bit ? Color{ 16, 185, 129, 220 } : Color{ 30, 41, 59, 255 });

            DrawRectangle(x, y, celdaTam, celdaTam, fondo);
            DrawRectangleLines(x, y, celdaTam, celdaTam, (idx == 4) ? WHITE : GRAY);
            DrawText(etiquetas[idx], x + 6, y + 8, 11, WHITE);
            DrawText(bit ? "1" : "0", x + 36, y + 34, 28, WHITE);
        }
    }

    int infoY = 390;
    uint64_t totalOps = 0;
    for (auto v : tel) totalOps += v;

    DrawText("TELEMETRIA DEL NUCLEO:", panelX, infoY, 15, SKYBLUE);
    DrawText(TextFormat("RAM Cifrada: %zu bytes", nucleo.bytesEnRAM()), panelX, infoY + 25, 14,
             nucleo.esValido() ? GREEN : GRAY);
    DrawText(TextFormat("Aduana: %s", nucleo.esValido() ? "VALIDADO" : "VACIO / RECHAZADO"),
             panelX, infoY + 48, 14, nucleo.esValido() ? LIME : ORANGE);
    DrawText(TextFormat("Operaciones: %llu", static_cast<unsigned long long>(totalOps)),
             panelX, infoY + 71, 14, LIGHTGRAY);

    DrawText("ULTIMA SALIDA (GET):", panelX, infoY + 130, 15, GOLD);
    DrawRectangle(panelX, infoY + 152, 295, 34, Color{ 15, 23, 42, 255 });
    DrawText(ultimoDatoLeido.c_str(), panelX + 10, infoY + 160, 16, WHITE);
}

} // namespace klib::ui
