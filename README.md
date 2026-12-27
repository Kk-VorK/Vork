# klib — Arquitectura Celular Eucariota, Motor VorDB y Demonio `klibd`

**Versión:** `v2.5.0` · **Plataforma:** Raspberry Pi 5 (ARM64) · **SO:** Debian 13 (Trixie) · **Estándar:** C++23 / POSIX / Python 3.13

`klib` es un ecosistema de almacenamiento en memoria blindada, persistencia atómica y comunicación entre procesos (IPC / REST / RESP) escrito en **C++23** sobre POSIX. Los binarios de servicio no requieren dependencias externas en ejecución; la compilación del proyecto sí usa **Eigen3**, **Python 3** y **pybind11** (ver sección 4).

---

## 1. Geometría y Modelo Celular en Tres Capas (100 % Cerradas)

La arquitectura organiza el sistema en tres capas concéntricas inspiradas en una **célula eucariota** y en la geometría de bipirámide interior con cubo envolvente:

| Capa | Analogía Celular | Módulos y Binarios | Responsabilidad Técnica | Estado (`v2.5.0`) |
| :--- | :--- | :--- | :--- | :--- |
| **Capa 1** | **Núcleo Celular**<br>*(Centro 0,0,0 y Bipirámide)* | `core/`, `math/`, `sys/`, `db/`, `fs/` | Aduana `VortexCompatible`, ofuscación XOR en RAM, páginas `mlock` (16 KiB) + `MADV_DONTDUMP`, tablas Big-Endian, WAL `VORWAL01` y bóvedas `.k` (`VORDB002`). | **100 % CERRADA** |
| **Capa 2** | **Membrana Nuclear**<br>*(Frontera Local IPC)* | `ipc/`, `klibd`, `VorClient`, `k-cli` (`k-*`) | Demonio residente sobre *Unix Domain Socket* (`/run/klibd/vortex.sock`, permisos `0660`), protocolo binario `KIPC0001`, namespace compartido para el grupo del socket + ACL granular opcional por UID (`SO_PEERCRED` + `--acl-file`) y suite CLI estilo BusyBox. | **100 % CERRADA** |
| **Capa 3** | **Membrana Plasmática**<br>*(Frontera Externa)* | `klib-redis` (`src/redis.cpp`), `klib-http` (`src/http.cpp`), `sdk/python/` (`klib_sdk`) | Pasarela RESP2 con AUTH opcional y límites estrictos, API REST/JSON tipada (`R3`, `Moment`, `bytes`) con panel web protegido y cabeceras CSP, y SDK Python autocontenido. | **100 % CERRADA** |

---

## 2. Evolución Consolidada (`v1.0.0` → `v2.5.0`)

* **`v1.0.0` – `v2.1.0` (Cierre de Capas 1 y 2):** Motor `VorDB` multi-tabla con `std::shared_mutex`, diario binario `VORWAL01` con `fdatasync()`, formato atómico `VORDB002` (`.k`), demonio `klibd` con socket `0660` y ACL granular opcional (`--acl-file`), y suite `k-cli`.
* **`v2.2.0` (Apertura Capa 3 — Puente RESP):** Binario `klib-redis` (`src/redis.cpp`) en C++23 puro con soporte del protocolo RESP2 para clientes estándar del ecosistema Redis.
* **`v2.3.0` (Membrana Plasmática REST/JSON):** Binario `klib-http` (`src/http.cpp`) sin dependencias externas con autenticación `Bearer` en tiempo constante y endurecimiento `systemd`.
* **`v2.4.0` (Tipos Geométricos/Hardware y UI Embebida):** Soporte JSON nativo para vectores espaciales `klib::R3` (`[x,y,z]`), instantáneas de hardware `klib::Moment` (`GET /v1/hardware`), blobs `bytes` (`0x...`) y panel web autocontenido en `GET /`.
* **`v2.5.0` (Cierre de Capa 3, Hardening y Pruebas):** Cliente `sdk/python/klib_client.py` y `sdk/python/klib_store.py` con cero dependencias externas y serialización binaria exacta de los campos crudos de fecha/hora en `Moment`; bindings nativos `pybind11` (`klib.so`) y paquete Python `klib_sdk`; suite CTest con pruebas unitarias, de integración y de seguridad; hardening de IPC, HTTP y Redis (ACL opcional, límites, timeouts, login shell sin filtrado, CSP y AUTH opcional). Unificación de versión a `2.5.0` en build, binarios y documentación.

---

## 3. Estructura del Repositorio

```text
klib/
├── CMakeLists.txt                  # Compilación unificada C++23 (klibd, k-cli, klib-redis, klib-http, klib.so, klib_tests)
├── README.md                       # Documentación principal v2.5.0
├── ROADMAP.md                      # Hoja de ruta e hitos consolidados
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
│   ├── klib_client.py              # SDK Python autocontenido (cero dependencias externas)
│   └── klib_store.py               # Capa de alto nivel (tablas JSON, caché TTL)
├── tests/                          # Suite CTest (unitarias, integración y seguridad)
├── systemd/
│   ├── klibd.service               # Servicio systemd del núcleo IPC
│   └── klib-http.service           # Servicio systemd de la Membrana Plasmática HTTP
└── PDF/                            # Documentación técnica arquitectónica por versión
```

---

## 4. Dependencias, Compilación, Instalación y Pruebas

### Dependencias reales

* **Compilador C++23** (GCC 14 en Debian 13) y **CMake ≥ 3.25**; se compila con `-O3 -march=native`.
* **Eigen3 ≥ 3.4** (`find_package(Eigen3 3.4 REQUIRED NO_MODULE)`): lo incluyen `include/klib/math/analysis.hpp` y `py/math.cpp` y se propaga por `klib_headers`.
* **Python 3.13** (`Interpreter` y `Development`) y **pybind11**: obligatorios para configurar el proyecto, incluso si solo se compilan los binarios C++.
* **Threads** (POSIX) para demonio, puentes y pruebas.
* Las cabeceras de Capa 1/2 son *header-only* en `include/klib/`.

### Compilación y pruebas

```bash
# 1. Configurar (genera compile_commands.json) y compilar
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build -j$(nproc)

# 2. Ejecutar la suite completa (7 suites: vor, vordb, wal, vault, ipc, http, security)
ctest --test-dir build --output-on-failure

# 3. Verificar el módulo nativo antes de instalar
PYTHONPATH=build python3 -c "import klib"
```

`compile_commands.json` solo se genera con `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` (en el repositorio existe un enlace simbólico a `build/compile_commands.json`).

### Instalación y despliegue

```bash
# Instalar binarios, módulo nativo klib.so y paquete Python klib_sdk
sudo cmake --install build
```

La instalación usa rutas absolutas: binarios en `/usr/local/bin`, módulo nativo `klib.so` en `${Python3_SITEARCH}` y el SDK Python como paquete `klib_sdk` en `${Python3_SITELIB}/klib_sdk` (así no se sombrea `klib.so`, ya que en Debian `SITEARCH` y `SITELIB` coinciden). Para empaquetado/pruebas en otro prefijo usa `DESTDIR` (por ejemplo `DESTDIR=/tmp/stage cmake --install build`); `--prefix` no reubica esas rutas absolutas.

```bash
# Generar token de frontera HTTP (256 bits)
sudo mkdir -p /etc/klibd
echo "KLIB_HTTP_TOKEN=$(openssl rand -hex 32)" | sudo tee /etc/klibd/http.token > /dev/null
sudo chown kvrvkhvn:klibd /etc/klibd/http.token
sudo chmod 640 /etc/klibd/http.token

# Activar servicios systemd
sudo cp systemd/klibd.service systemd/klib-http.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now klibd.service klib-http.service
```

---

## 5. Seguridad y Control de Acceso

### Capa 2 — IPC y bóvedas

* El socket Unix `/run/klibd/vortex.sock` se crea con permisos **`0660`** (propietario/grupo), y `systemd` reserva `/run/klibd` con `RuntimeDirectoryMode=0770`. **No existe aislamiento automático por UID**: todos los procesos con acceso al socket (mismo grupo) comparten el espacio de nombres de bóvedas.
* El control de acceso granular es **opcional** y se activa con `klibd --acl-file RUTA`. El demonio obtiene el UID real del cliente mediante `SO_PEERCRED` y aplica reglas por línea:
  * `<uid> = <boveda>:rw|<boveda>:ro[, ...]`
  * `<uid> = *` o `<uid> = * :rw|:ro` para comodín de todas las bóvedas.
  * Sin `--acl-file`, cualquier cliente con acceso al socket puede operar sobre cualquier bóveda.
* En disco, las bóvedas se guardan como `<boveda>.k` (`VORDB002`) y `<boveda>.w` (`VORWAL01`) **sin prefijos de UID**; `klibd` ignora el UID al construir el nombre interno del archivo.
* El "cifrado" de RAM y `.k` es ofuscación XOR con clave de sesión más integridad FNV-1a: no es cifrado autenticado criptográfico. El protocolo IPC `KIPC0001` valida cabecera de 16 bytes, máximo 32 MiB de payload, timeouts de 15 s y hasta 128 clientes concurrentes.

### Capa 3 — HTTP y Redis

* **`klib-http`** exige un token `Bearer` de al menos 32 caracteres desde `KLIB_HTTP_TOKEN` o `--token-file` (por defecto `/etc/klibd/http.token`, con formato `KLIB_HTTP_TOKEN=...` o token en texto plano) y lo compara en tiempo constante. `/v1/*` y `/ui/app.js` requieren `Authorization: Bearer` o la cookie de sesión `klib_session` (`HttpOnly; SameSite=Strict`) emitida por `POST /ui/login`. **`/` y `/ui` sirven públicamente un shell mínimo de login sin rutas, endpoints ni versión**, y solo con autenticación devuelven el panel HTML completo; el JS del panel usa `sessionStorage` para recordar la bóveda seleccionada. Todas las respuestas incluyen cabeceras de endurecimiento (`Content-Security-Policy` con `script-src 'self'`, `X-Frame-Options: DENY`, `X-Content-Type-Options: nosniff`, `Cache-Control: no-store`, `Referrer-Policy: no-referrer`, `Permissions-Policy`). Límites: deadline de 15 s, 128 clientes, 64 KiB de cabeceras, 64 cabeceras y 1 MiB de cuerpo; en consultas, `limit` y `last` usan **`100` por defecto y máximo `1000`** (los valores fuera de rango se acotan; los no numéricos devuelven `400`).
* **`klib-redis`** traduce RESP2 a tablas `dbN` (`SELECT` de `0` a `63`, TTL en la clave auxiliar `__ttl__:<clave>`). Soporta autenticación opcional: token desde `KLIB_REDIS_TOKEN` o `--token-file` (formato `KLIB_REDIS_TOKEN=...` o texto plano; si se configura debe tener ≥ 32 caracteres). Con token activo, el cliente debe enviar `AUTH <token>` antes de operar (comparación en tiempo constante; respuestas `NOAUTH` / `WRONGPASS`); sin token, `AUTH` no está configurado. Límites por defecto: 1024 argumentos por comando, bulk máximo de 1 MiB, línea máxima de 8 KiB, timeout de cliente de 15 s, 128 clientes concurrentes y listados `KEYS`/`DBSIZE` acotados a 1000 elementos.

---

## 6. Referencia Rápida de Uso

### A. API REST/JSON (`klib-http` en `127.0.0.1:8085`)

`GET /` muestra el shell de login; tras autenticar con el token se sirve el panel de observabilidad. `GET /v1/health` devuelve la versión del servicio (`2.5.0`).

```bash
export KLIB_HTTP_TOKEN=$(grep '^KLIB_HTTP_TOKEN=' /etc/klibd/http.token | cut -d= -f2)

# Telemetría de memoria mlock (páginas 16 KiB) y hardware RPi 5
curl -s -H "Authorization: Bearer $KLIB_HTTP_TOKEN" http://127.0.0.1:8085/v1/stats
curl -s -H "Authorization: Bearer $KLIB_HTTP_TOKEN" http://127.0.0.1:8085/v1/hardware

# Listar con límite (100 por defecto, máximo 1000)
curl -s -H "Authorization: Bearer $KLIB_HTTP_TOKEN" \
  "http://127.0.0.1:8085/v1/kv/sensores?limit=100"

# Guardar vector R3 e instantánea Moment
curl -s -X PUT -H "Authorization: Bearer $KLIB_HTTP_TOKEN" \
  -d '{"type":"r3","value":[1.5,-2.0,9.81]}' \
  http://127.0.0.1:8085/v1/kv/sensores/acelerometro

curl -s -X PUT -H "Authorization: Bearer $KLIB_HTTP_TOKEN" \
  -d '{"type":"moment","value":"checkpoint_rpi5"}' \
  http://127.0.0.1:8085/v1/kv/sensores/estado
```

### B. Puente RESP/Redis (`klib-redis` en `127.0.0.1:6379`)

```bash
KLIB_REDIS_TOKEN="$(openssl rand -hex 32)" klib-redis --vault redis
# o bien: klib-redis --vault redis --token-file /etc/klibd/redis.token

redis-cli -a "$KLIB_REDIS_TOKEN" -p 6379 SET mi_clave valor
redis-cli -a "$KLIB_REDIS_TOKEN" -p 6379 GET mi_clave
```

### C. SDK Python (`klib_sdk`) y módulo nativo (`klib`)

Tras `cmake --install`, el SDK se importa como paquete `klib_sdk` (desde el árbol de fuentes también está en `sdk/python/`). `KlibClient` habla HTTP con `klib-http`, no IPC ni bindings nativos:

```python
from klib_sdk.klib_client import KlibClient

cli = KlibClient(vault="mi_servicio")
cli.create_table("sesiones")
cli.put("sesiones", "pos_nodo", (10.5, -3.2, 42.0))
cli.capture_moment("sesiones", "snap_inicio", label="arranque")
cli.save()
```

El módulo nativo `klib.so` expone las utilidades C++ de `math`, `sys` y `core` mediante `pybind11` (`import klib` con `PYTHONPATH=build` antes de instalar, o desde el *site-packages* tras instalar).

### D. Herramienta CLI (`k-cli` / alias `k-*`)

```bash
k-ping
k-stats
k-put api_key "secreto_123" --vault prod --type str
k-get api_key --vault prod
k-save --vault prod
```

---

## 7. Hoja de Ruta Futura

Consulta `ROADMAP.md` para el detalle. Próximos hitos planificados:

* **`v2.6.0` — Inspección en frío y Configuración Binaria Sellada (`.x`):** `k-inspect` para auditar `.k`/`.w` en solo lectura con verificación FNV-1a y métricas, y formato `VORCFG01` con `k-cli config` (`compile` / `show`) para ACLs y configuración sellada.
* **`v2.7.0` — Superposición de Bóvedas (*Overlay Vaults*):** vistas por capas (`base:ro` + `upper:rw`) con *tombstones* y `MERGE_OVERLAY` para promover cambios validados a la base.
* **`v3.0.0+`:** transporte cifrado inter-nodo (`klib/net`) y clustering, traductores/SDKs multi-lenguaje y operación avanzada con backups verificados.
