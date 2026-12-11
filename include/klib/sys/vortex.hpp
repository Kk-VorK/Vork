#pragma once
#include <array>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include "../math/space.hpp"

namespace klib {

// Nombres semánticos de los 9 vértices/nodos del Octaedro
enum class OctahedronNode : std::size_t {
    PoloNorte_Constructor = 0,
    AristaSupIzq_Digitor  = 1,
    AristaSupDer_Lector   = 2,
    EcuadorNorte          = 3,
    EcuadorSur            = 4,
    EcuadorDer_Visor      = 5,
    AristaInf_Impresor    = 6,
    Centro_Nuller         = 7,
    PoloSur_Destructor    = 8
};

template <typename T>
class VorticeDato {
private:
    std::unique_ptr<T> dato_{nullptr};
    bool valido_{false};
    std::array<bool, 9> nodos_activos_{};

    void activar(OctahedronNode nodo) {
        nodos_activos_[static_cast<std::size_t>(nodo)] = true;
    }

public:
    VorticeDato() { apagarTodo(); }
    ~VorticeDato() { destructor(); }

    // Evita copias accidentales de punteros únicos, pero permite mover (C++20)
    VorticeDato(const VorticeDato&) = delete;
    VorticeDato& operator=(const VorticeDato&) = delete;
    VorticeDato(VorticeDato&&) noexcept = default;
    VorticeDato& operator=(VorticeDato&&) noexcept = default;

    void apagarTodo() {
        nodos_activos_.fill(false);
    }

    bool estaActivo(std::size_t i) const {
        return i < 9 ? nodos_activos_[i] : false;
    }

    bool esValido() const { return valido_ && dato_ != nullptr; }

    // 0. Polo Norte: Constructor
    void constructor() {
        if (!dato_) dato_ = std::make_unique<T>();
        activar(OctahedronNode::PoloNorte_Constructor);
    }

    // 7. Centro: Nuller (resetea al valor neutro sin liberar memoria)
    void nuller() {
        if (dato_) *dato_ = T{};
        valido_ = false;
        activar(OctahedronNode::Centro_Nuller);
    }

    // Asignación directa programática (útil para UI / FastAPI / Tests sin bloquear std::cin)
    void asignar(T valor) {
        if (!dato_) constructor();
        nuller();
        *dato_ = std::move(valor);
        valido_ = true;
        activar(OctahedronNode::AristaSupIzq_Digitor);
    }

    // 1. Arista Superior Izq: Digitor (entrada interactiva por consola)
    void digitor(const std::string& prompt = "Introduce dato: ") {
        if (!dato_) constructor();
        nuller();
        std::cout << prompt;
        if (std::cin >> *dato_) {
            valido_ = true;
        }
        activar(OctahedronNode::AristaSupIzq_Digitor);
    }

    // 2. Arista Superior Der: Lector desde fichero
    bool lector(const std::string& ruta) {
        if (!dato_) constructor();
        nuller();
        std::ifstream f(ruta);
        if (f.is_open() && (f >> *dato_)) {
            valido_ = true;
            activar(OctahedronNode::AristaSupDer_Lector);
            return true;
        }
        return false;
    }

    // 5. Ecuador Derecho: Visor
    void visor() {
        if (dato_) {
            std::cout << ">> [Vortice]: " << *dato_ << '\n';
            activar(OctahedronNode::EcuadorDer_Visor);
        }
    }

    // 6. Arista Inferior: Impresor a fichero
    bool impresor(const std::string& ruta) {
        if (!dato_) return false;
        std::ofstream f(ruta);
        if (f.is_open()) {
            f << *dato_ << '\n';
            activar(OctahedronNode::AristaInf_Impresor);
            return true;
        }
        return false;
    }

    // 8. Polo Sur: Destructor simétrico
    void destructor() {
        nuller();
        dato_.reset();
        activar(OctahedronNode::PoloSur_Destructor);
    }

    // Geometría en R^3 de los 9 nodos del Octaedro para renderizado 3D
    static constexpr std::array<R3, 9> geometriaOctaedro(double radio = 2.5) {
        return {{
            R3(0.0, 0.0,  radio),  // 0: Polo Norte (Constructor)
            R3(-radio, 0.0, 0.0),  // 1: Ecuador Oeste (Digitor)
            R3( radio, 0.0, 0.0),  // 2: Ecuador Este (Lector)
            R3(0.0,  radio, 0.0),  // 3: Ecuador Norte
            R3(0.0, -radio, 0.0),  // 4: Ecuador Sur
            R3( radio * 0.7,  radio * 0.7, 0.0), // 5: Visor
            R3(0.0, -radio * 0.7, -radio * 0.7), // 6: Impresor
            R3(0.0, 0.0, 0.0),     // 7: Centro (Nuller)
            R3(0.0, 0.0, -radio)   // 8: Polo Sur (Destructor)
        }};
    }
};

} // namespace klib
