# klib — Arquitectura Celular Eucariota, Motor VorDB y Demonio `klibd`

**Versión:** `v2.5.0` · **Plataforma:** Raspberry Pi 5 (ARM64) · **SO:** Debian 13 (Trixie) · **Estándar:** C++23 / POSIX / Python 3.13

`klib` es un ecosistema de almacenamiento en memoria blindada, persistencia atómica y comunicación entre procesos (IPC / REST / RESP) escrito en **C++23 puro sin dependencias externas**.

---

## 1. Geometría y Modelo Celular en Tres Capas (100 % Cerradas)

La arquitectura organiza el sistema en tres capas concéntricas inspiradas en una **célula eucariota** y en la geometría de bipirámide interior con cubo envolvente:

| Capa | Analogía Celular | Módulos y Binarios | Responsabilidad Técnica | Estado (`v2.5.0`) |
| :--- | :--- | :--- | :--- | :--- |
| **Capa 1** | **Núcleo Celular**<br>*(Centro 0,0,0 y Bipirámide)* | `core/`, `math/`, `sys/`, `db/`, `fs/` | Aduana `VortexCompatible`, cifrado XOR en RAM, páginas `mlock` (16 KiB) + `MADV_DONTDUMP`, tablas Big-Endian, WAL `VORWAL01` y bóvedas `.k` (`VORDB002`). | **100 % CERRADA** |
| **Capa 2** | **Membrana Nuclear**<br>*(Frontera Local IPC)* | `ipc/`, `klibd`, `VorClient`, `k-cli` (`k-*`) | Demonio residente sobre *Unix Domain Socket* (`/run/klibd/vortex.sock`), protocolo binario `KIPC0001`, ACL opcional por UID (`SO_PEERCRED` + `--acl-file`) y suite CLI estilo BusyBox. | **100 % CERRADA** |
| **Capa 3** | **Membrana Plasmática**<br>*(Frontera Externa)* | `klib-redis` (`src/redis.cpp`), `klib-http` (`src/http.cpp`), `sdk/python/klib_client.py` | Pasarela RESP2 compatible con Redis, API REST/JSON tipada (`R3`, `Moment`, `bytes`), panel web embebido de observabilidad y SDK Python autocontenido. | **100 % CERRADA** |

---

## 2. Evolución Consolidada (`v1.0.0` → `v2.5.0`)

* **`v1.0.0` – `v2.1.0` (Cierre de Capas 1 y 2):** Motor `VorDB` multi-tabla con `std::shared_mutex`, diario binario `VORWAL01` con `fdatasync()`, formato atómico `VORDB002` (`.k`), demonio `klibd` con `SO_PEERCRED` + ACL opcional (`--acl-file`) y suite `k-cli`.
* **`v2.2.0` (Apertura Capa 3 — Puente RESP):** Binario `klib-redis` (`src/redis.cpp`) en C++23 puro con soporte del protocolo RESP2 para clientes estándar del ecosistema Redis.
* **`v2.3.0` (Membrana Plasmática REST/JSON):** Binario `klib-http` (`src/http.cpp`) sin dependencias externas con autenticación `Bearer` en tiempo constante y endurecimiento `systemd`.
* **`v2.4.0` (Tipos Geométricos/Hardware y UI Embebida):** Soporte JSON nativo para vectores espaciales `klib::R3` (`[x,y,z]`), instantáneas de hardware `klib::Moment` (`GET /v1/hardware`), blobs `bytes` (`0x...`) y panel web autocontenido en `GET /`.
* **`v2.5.0` (Cierre de Capa 3 — SDK Python):** Cliente `sdk/python/klib_client.py` con cero dependencias externas y serialización binaria exacta de los campos crudos de fecha/hora en `Moment`.

---

## 3. Estructura del Repositorio

```text
k/
├── CMakeLists.txt                  # Compilación unificada C++23 (klibd, k-cli, klib-redis, klib-http, klib.so)
├── README.md                       # Documentación principal v2.5.0
├── include/klib/
│   ├── core/                       # vor.hpp, memguard.hpp, time.hpp, traits.hpp
│   ├── db/                         # vordb.hpp, wal.hpp, index.hpp
│   ├── fs/                         # vault.hpp (VORDB002)
│   ├── ipc/                        # protocol.hpp (KIPC0001), client.hpp (VorClient)
│   ├── math/                       # space.hpp (Real, R<N>, Tau, SpacetimePoint)
│   └── sys/                        # instant.hpp, hardware.hpp, moment.hpp
├── src/
│   ├── klibd.cpp                   # Demonio residente del sistema (Capa 2)
│   ├── k_cli.cpp                   # Suite CLI multifunción estilo BusyBox
│   ├── redis.cpp                   # Puente RESP2 compatible con Redis (Capa 3)
│   └── http.cpp                    # Puente REST/JSON + Panel Web embebido (Capa 3)
├── py/                             # Bindings nativos pybind11 (klib.so)
├── sdk/python/
│   └── klib_client.py              # SDK Python autocontenido (cero dependencias externas)
├── systemd/
│   ├── klibd.service               # Servicio systemd del núcleo IPC
│   └── klib-http.service           # Servicio systemd de la Membrana Plasmática HTTP
└── PDF/                            # Documentación técnica arquitectónica por versión
```

---

## 4. Compilación y Despliegue en Raspberry Pi 5

```bash
# 1. Compilar e instalar todos los binarios
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
sudo cmake --install build

# 2. Generar token de frontera HTTP (256 bits)
sudo mkdir -p /etc/klibd
echo "KLIB_HTTP_TOKEN=$(openssl rand -hex 32)" | sudo tee /etc/klibd/http.token > /dev/null
sudo chown kvrvkhvn:klibd /etc/klibd/http.token
sudo chmod 640 /etc/klibd/http.token

# 3. Activar servicios systemd
sudo cp systemd/klibd.service systemd/klib-http.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now klibd.service klib-http.service
```

---

## 5. Referencia Rápida de Uso

### A. API REST/JSON (`klib-http` en `127.0.0.1:8085`)
Panel web de observabilidad disponible en **`http://127.0.0.1:8085/`** (requiere `KLIB_HTTP_TOKEN`).

```bash
export KLIB_HTTP_TOKEN=$(grep '^KLIB_HTTP_TOKEN=' /etc/klibd/http.token | cut -d= -f2)

# Telemetría de memoria mlock (páginas 16 KiB) y hardware RPi 5
curl -s -H "Authorization: Bearer $KLIB_HTTP_TOKEN" http://127.0.0.1:8085/v1/stats
curl -s -H "Authorization: Bearer $KLIB_HTTP_TOKEN" http://127.0.0.1:8085/v1/hardware

# Guardar vector R3 e instantánea Moment
curl -s -X PUT -H "Authorization: Bearer $KLIB_HTTP_TOKEN"      -d '{"type":"r3","value":[1.5,-2.0,9.81]}'      http://127.0.0.1:8085/v1/kv/sensores/acelerometro

curl -s -X PUT -H "Authorization: Bearer $KLIB_HTTP_TOKEN"      -d '{"type":"moment","value":"checkpoint_rpi5"}'      http://127.0.0.1:8085/v1/kv/sensores/estado
```

### B. SDK Python Autocontenido (`sdk/python/klib_client.py`)
```python
from sdk.python.klib_client import KlibClient

cli = KlibClient(vault="mi_servicio")
cli.create_table("sesiones")
cli.put("sesiones", "pos_nodo", (10.5, -3.2, 42.0))
cli.capture_moment("sesiones", "snap_inicio", label="arranque")
cli.save()
```

### C. Herramienta CLI (`k-cli` / alias `k-*`)
```bash
k-ping
k-stats
k-put api_key "secreto_123" --vault prod --type str
k-get api_key --vault prod
k-save --vault prod
```

---

## 6. Hoja de Ruta Futura (`v3.0.0+`)

* **`v3.0.0` — Transporte Cifrado Inter-Nodo (`klib/net`) y Clustering:** Replicación y envío de bloques binarios `VORDB002` cifrados entre múltiples nodos de red, además de soporte TLS nativo o túneles cifrados para exposición remota segura.
* **`v3.1.0` — Traductores (SDKs Multi-Lenguaje):** Expansión de la Capa 3 bajo demanda hacia nuevos lenguajes (`TypeScript/JS`, `Rust`, `Go`) conforme se conecten servicios o aplicaciones web de terceros a `klib-http`.
* **`v3.2.0` — Operación Avanzada, Observabilidad Histórica y Backups:** Suite de pruebas automatizadas de extremo a extremo (`CTest`), rotación/exportación verificada de bóvedas `.k` y métricas de latencia por endpoint.
