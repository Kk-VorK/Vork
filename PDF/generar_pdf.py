import weasyprint

html = """<!DOCTYPE html>
<html lang="es">
<head>
<meta charset="UTF-8">
<style>
  @page { size: A4; margin: 18mm; }
  body { font-family: sans-serif; color: #1e293b; line-height: 1.45; font-size: 10pt; }
  .header { border-bottom: 2px solid #0284c7; padding-bottom: 10px; margin-bottom: 16px; }
  h1 { color: #0f172a; font-size: 18pt; margin: 0 0 4px 0; }
  .sub { color: #64748b; font-size: 9pt; }
  h2 { color: #0369a1; font-size: 12pt; border-left: 4px solid #0284c7; padding-left: 8px; margin-top: 18px; break-after: avoid; }
  table { width: 100%; border-collapse: collapse; margin-top: 8px; font-size: 9pt; break-inside: avoid; }
  th { background: #0f172a; color: #fff; text-align: left; padding: 7px 8px; }
  td { border: 1px solid #cbd5e1; padding: 6px 8px; }
  tr:nth-child(even) { background: #f8fafc; }
  .ok { color: #15803d; font-weight: bold; }
  .pend { color: #b45309; font-weight: bold; }
  .card { background: #f1f5f9; border-left: 3px solid #0284c7; padding: 8px 12px; margin-bottom: 8px; break-inside: avoid; }
  .card strong { color: #0f172a; }
  code { background: #e2e8f0; padding: 1px 4px; border-radius: 3px; font-family: monospace; font-size: 8.5pt; }
</style>
</head>
<body>

<div class="header">
  <h1>klib · Arquitectura C++20, VorCore y VorDB</h1>
  <div class="sub">Versión v1.1.0-dev · Raspberry Pi 5 (Debian Trixie ARM64) · C++20 / POSIX / pybind11</div>
</div>

<h2>1. Hitos Consolidados</h2>
<ul>
  <li><strong>Release v1.0.0 y Respaldo en Forgejo:</strong> Compilación optimizada (<code>-O3</code>) en ARM64 y publicación bajo <code>Cpp/klib</code> con etiqueta anotada <code>v1.0.0</code>.</li>
  <li><strong>Módulo Python Unificado (<code>klib.so</code>):</strong> Fusión de <code>math</code>, <code>sys</code> y <code>core</code> en un único binario mediante <code>py/module.cpp</code>.</li>
  <li><strong>Base de Datos en RAM (<code>VorDB</code>):</strong> Almacén clave-valor polimórfico donde cada celda vive cifrada dentro de su propio <code>VorticeDato</code>.</li>
  <li><strong>Super-Vórtice y Archivos <code>.k</code> (<code>KFileVault</code>):</strong> Contenedor <code>VORDB001</code> con semilla efímera de 64 bits, cifrado <code>Xorshift64</code>, integridad <code>FNV-1a</code> y escritura atómica C POSIX (<code>open</code>, <code>write</code>, <code>fsync</code>, <code>rename</code>).</li>
</ul>

<h2>2. Arquitectura por Capas (Bipirámide + Cubo Envolvente)</h2>
<table>
  <tr><th>Capa Geométrica</th><th>Módulo en klib</th><th>Función Técnica</th><th>Estado</th></tr>
  <tr><td><strong>Centro (0,0,0)</strong></td><td><code>Nuller / destructorSeguro</code></td><td>Sobrescritura explícita de RAM con ceros antes de liberar memoria.</td><td class="ok">Operativo</td></tr>
  <tr><td><strong>Bipirámide Interior</strong></td><td><code>klib/core</code> (<code>VorCore</code>)</td><td>Aduana <code>VortexCompatible</code>, cifrado en RAM y telemetría 3×3.</td><td class="ok">Operativo</td></tr>
  <tr><td><strong>Super-Vórtice</strong></td><td><code>klib/db</code> (<code>VorDB</code>)</td><td>Indexación clave-valor cifrada y empaquetado opaco en reposo.</td><td class="ok">Operativo</td></tr>
  <tr><td><strong>Cubo · Base (Disco)</strong></td><td><code>klib/fs</code> (<code>KFileVault</code>)</td><td>Persistencia atómica en archivos <code>.k</code> mediante llamadas C POSIX.</td><td class="ok">Operativo</td></tr>
  <tr><td><strong>Cubo · Laterales (IPC)</strong></td><td><code>klib/ipc</code> (<code>bus.hpp</code>)</td><td>Comunicación ultrarrápida entre procesos locales vía <em>Unix Sockets</em>.</td><td class="pend">Pendiente</td></tr>
  <tr><td><strong>Cubo · Frontal (Red)</strong></td><td><code>klib/net</code> (<code>tunnel.hpp</code>)</td><td>Transporte de paquetes binarios cifrados por TCP/UDP y WebSockets.</td><td class="pend">Pendiente</td></tr>
</table>

<h2>3. Caminos de Evolución (Hoja de Ruta)</h2>
<div class="card"><strong>Camino 1 · Demonio de Sistema <code>klibd</code> e IPC:</strong> Servicio persistente en Debian Trixie sobre <code>/run/klib.sock</code> (POSIX sockets) para servir <code>VorDB</code> en RAM a múltiples procesos locales.</div>
<div class="card"><strong>Camino 2 · Tablas en <code>VorDB</code> y <code>mlock()</code>:</strong> Espacios de nombres por tabla, consultas por prefijo y bloqueo de páginas en RAM física (<code>mlock</code> / <code>MADV_DONTDUMP</code>) para impedir volcado a <em>swap</em>.</div>
<div class="card"><strong>Camino 3 · Pasarela FastAPI y Tiempo Real:</strong> Exposición de <code>klib.so</code> mediante API REST y WebSockets para telemetría y gestión remota de <code>VorDB</code>.</div>
<div class="card"><strong>Camino 4 · Transporte <code>net</code> y WebAssembly:</strong> Envío de bloques <code>VORDB001</code> entre nodos y compilación del visualizador 3D <code>raylib</code> a <code>.wasm</code> para ejecución en navegador.</div>

</body>
</html>
"""

weasyprint.HTML(string=html).write_pdf("klib_arquitectura_v1_1.pdf")
print("PDF generado correctamente: klib_arquitectura_v1_1.pdf")
