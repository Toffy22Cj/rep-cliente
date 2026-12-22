# Auditoría Final de Integración — `rep-launcher` (Post-Corrección)

**Fecha:** 2026-12-22  
**Repositorios auditados:**
- `/home/carlos/Proyectos/rep-cliente` (rama `develop`, sin commits automáticos)
- `/home/carlos/Proyectos/REP` (rama `feat/rust-migration`, sin commits automáticos)

**Hardware objetivo:** Ubuntu Desktop / Ubuntu Server sobre Intel Celeron N4500 (2 núcleos, 8 GB RAM)  
**Entorno de verificación:** Linux x86_64 (AMD Ryzen 7 7730U, 16 hilos, 15 377 MB RAM, GCC 16.2.1, Qt 6.12.1, CMake 4.5.2, SQLite 3.55.0, `systemd-analyze`, `desktop-file-validate`, sin demonio Docker ni VM Ubuntu activa)

---

## 1. Estado Final de Aprobación

**Estado:** **`APROBADO PARA INTEGRACIÓN (COMMIT) — PENDIENTE PRUEBA DE ACEPTACIÓN EN UBUNTU REAL`**

- **Hallazgos críticos:** 0
- **Hallazgos altos abiertos:** 0 (`A-1` corregido y verificado con `systemd-analyze verify`)
- **Hallazgos medios abiertos:** 0 (`M-1` a `M-6` corregidos y cubiertos por pruebas automatizadas y de staging)
- **Hallazgos bajos abiertos:** 1 opcional (`B-4`: `PR_SET_PDEATHSIG`, dejado intencionalmente fuera por decisión explícita para no introducir efectos colaterales en propiedad/ciclo de vida; `B-1` a `B-3` corregidos)
- **Compatibilidad intacta:** cero modificaciones a `repcore`, `appRep`, contratos JSON, rutas API o pruebas previas; `SERVER_HOST` sigue teniendo `0.0.0.0` por defecto y `REP_API_URL` conserva su prioridad en `ApiConfig.h`.

---

## 2. Hallazgos Corregidos

| ID | Severidad original | Corrección aplicada | Verificación |
|---|---|---|---|
| **A-1** | Alto | Movidos `StartLimitIntervalSec=120` y `StartLimitBurst=5` de `[Service]` a `[Unit]` en `empaquetado/linux/rep-server-launcher.service`. | `systemd-analyze verify`: 0 `Unknown key` / 0 directivas ignoradas. |
| **M-1** | Medio | `--client` es ahora opcional en `--mode server` dentro de `instalar-ubuntu.sh`; sin `--client` no se instala `appRep`, no se escribe `client_bin=` en `launcher.conf` ni se instala `rep.desktop`. | Prueba aislada `--mode server --staging-root` sin `--client`: PASS. |
| **M-2** | Medio | `instalar-ubuntu.sh` resuelve `docs/LAUNCHER.md` (o `--doc <md>`), lo instala en `/opt/rep/share/doc/rep/LAUNCHER.md` (`root:root 0644`) y avisa explícitamente si no existe. | Verificado archivo presente en instalación aislada headless y desktop. |
| **M-3** | Medio | Añadido `empaquetado/linux/rep-tmpfiles.conf` (instalado en `/usr/lib/tmpfiles.d/rep.conf` + `systemd-tmpfiles --create`), y actualizado `ReadWritePaths=/var/lib/rep /var/log/rep -/var/backups/rep /run/rep` compatible con `ProtectSystem=strict`. | `systemd-analyze verify` + comprobación de `rep.conf` y permisos `0700` en staging. |
| **M-4** | Medio | `LauncherController::performBackup()` compara ahora la ruta canónica de `server.state.dataDir` contra `m_config.dataDirPath` antes de considerar activo el backend gestionado para ese backup. | Nueva prueba `tst_launcher::backupAisladoPorDataDirYValidacionEnFrio`: verifica online en `data-live`, frío en `data-cold` con mismo `runtimeDir` y rechazo por `PRAGMA integrity_check` en `data-cold-corrupt`. |
| **M-5** | Medio | Añadido `ExitCode::BackendUnhealthy = 11` y tratamiento explícito de `ProbeStatus::RepUnhealthy` en `LauncherController::onInitialProbeFinished()`: no inicia un duplicado ni toca el proceso degradado. | Nueva prueba `tst_launcher::backendDegradadoNoIniciaDuplicado` (modos desktop y server): PASS. |
| **M-6** | Medio | `ConfigManager::defaultConfigPath(Server)` prioriza `/etc/rep/launcher.conf` (o `REP_SYSTEM_SERVER_CONFIG`) siempre que exista y sea legible, manteniendo `--config` y sin alterar el Modo Escritorio. | Nueva prueba `tst_launcher::prioridadConfigServidorYRestriccionLoopbackEscritorio`: PASS. |
| **B-1** | Bajo | Modo Escritorio restringe cualquier dirección no-loopback (`!ConfigManager::isLoopbackHost`) en `launcher.conf`/entorno a `127.0.0.1` sin descubrimiento LAN; en CLI rechaza `--host` no-loopback salvo `--allow-non-loopback-desktop` (documentado). | Verificado en `tst_launcher` y prueba CLI en vivo. |
| **B-2** | Bajo | Llamadas a `::geteuid()` encapsuladas en `isCurrentUserRoot()` protegido con `#ifdef Q_OS_UNIX`. | Compilación limpia GCC 16.2.1 con 0 advertencias. |
| **B-3** | Bajo | `empaquetado/linux/rep.desktop` ajustado a `Categories=Education;`. | `desktop-file-validate`: salida vacía (0 errores, 0 hints). |
| **Deps & Perms** | Seguridad | `instalar-ubuntu.sh` añade verificación previa `ldd` de `libQt6Core`, `libQt6Network`, `libsqlite3` (y librerías GUI solo si se pasa `--client`) con instrucciones `apt` claras; corrige propietarios a `/opt/rep` (`root:root`), `/etc/rep` (`root:rep 0750`, `launcher.conf` `root:rep 0640`), `/var/{lib,log,backups}/rep` y `/run/rep` (`rep:rep 0700`). | Verificado en pruebas aisladas headless y desktop (`stat -c %a`). |

*(Nota sobre `B-4`: `PR_SET_PDEATHSIG` se mantuvo fuera de alcance según lo autorizado.)*

---

## 3. Archivos Modificados y Creados

### Repositorio `/home/carlos/Proyectos/rep-cliente` (rama `develop`, sin commits)
- **Nuevos (implementación y despliegue de `rep-launcher`):**
  - `launcher/ConfigManager.{h,cpp}` *(actualizado con `M-6`, `B-1`, `B-2`)*
  - `launcher/LauncherController.{h,cpp}` *(actualizado con `M-4`, `M-5`)*
  - `launcher/main.cpp` *(actualizado con `--allow-non-loopback-desktop` para `B-1`)*
  - `launcher/BackendMonitor.{h,cpp}`, `launcher/ProcessManager.{h,cpp}`, `launcher/SqliteBackupManager.{h,cpp}`, `launcher/LogManager.{h,cpp}`
  - `tests/tst_launcher.cpp` *(ampliado a 13 casos funcionales / 15 checks QtTest)*
  - `empaquetado/linux/rep-server-launcher.service` *(actualizado con `A-1`, `M-3`)*
  - `empaquetado/linux/rep-tmpfiles.conf` *(nuevo para `M-3`)*
  - `empaquetado/linux/rep.desktop` *(actualizado con `B-3`)*
  - `empaquetado/linux/instalar-ubuntu.sh` *(actualizado con `M-1`, `M-2`, `M-3`, validación `ldd`, permisos `root:rep` y `--staging-root`)*
  - `docs/LAUNCHER.md`, `docs/AUDITORIA_FINAL_LAUNCHER.md`
- **Modificados (integración CMake y documentación; 0 cambios en `repcore`/`appRep`):**
  - `CMakeLists.txt`, `tests/CMakeLists.txt`
  - `docs/ARQUITECTURA_CLIENTE.md`, `DOCUMENTACION.md`, `SECURITY.md`, `CHANGELOG.md`

### Repositorio `/home/carlos/Proyectos/REP` (rama `feat/rust-migration`, sin commits)
- **Modificados (soporte `SERVER_HOST` opcional con default `0.0.0.0`):**
  - `src/config.rs`, `src/main.rs`, `tests/unit_domain_tests.rs`
  - `README.md`, `docs/INSTALACION_Y_RED.md`

---

## 4. Pruebas Ejecutadas y Resultados

| Prueba / Validador | Resultado | Evidencia real tras las correcciones |
|---|---|---|
| `cargo clippy --offline --all-targets -- -D warnings` (`REP`) | **PASS** | 0 advertencias, 0 errores |
| `cargo test --offline` (`REP`) | **45 / 45 PASS** | Todas las suites unitarias, contrato, seguridad, red y `server_host_default_y_validacion` |
| `ctest --test-dir build --output-on-failure` (`rep-cliente`) | **6 / 6 PASS** | `tst_preguntamodel`, `tst_almacenlocal`, `tst_sincronizacion`, `tst_httpclient`, `tst_descubrimiento` + `tst_launcher` (**15 / 15 PASS** en 4.41 s) |
| `tst_launcher` — nuevas regresiones (`M-4`, `M-5`, `M-6`, `B-1`) | **PASS** | `backendDegradadoNoIniciaDuplicado`, `backupAisladoPorDataDirYValidacionEnFrio`, `prioridadConfigServidorYRestriccionLoopbackEscritorio` |
| `systemd-analyze verify rep-server-launcher.service` | **PASS** | 0 directivas ignoradas (solo aviso esperado de que `/opt/rep/bin/rep-launcher` aún no está instalado en este host) |
| `desktop-file-validate rep.desktop` | **PASS** | Salida vacía (0 errores, 0 hints) |
| `bash -n instalar-ubuntu.sh` | **PASS** | Sintaxis válida |
| Instalación headless aislada (`--mode server --staging-root`, sin `--client`) | **PASS** | Instaló `rep-launcher`, `rep-server`, `static/`, `LAUNCHER.md`, `rep.conf`, unidad systemd; omitió `appRep`, `client_bin=` y `rep.desktop`; permisos `750`/`640`/`700` verificados |
| Instalación desktop aislada (`--mode desktop --staging-root`, con `--client`) | **PASS** | Instaló `appRep`, `rep.desktop`, icono y `LAUNCHER.md`; pasó chequeo `ldd` |
| Restricción CLI `B-1` (`--mode desktop --host 192.168.1.50`) | **PASS** | Rechazado por defecto; aceptado únicamente con `--allow-non-loopback-desktop` |
| E2E en vivo Qt 6 ↔ Rust (`e2e_cliente_rust` contra `rep-launcher --mode server`) | **48 / 48 PASS** | 0 fallos (Descubrimiento HTTP/UDP 47800, Auth, Admin, Profesor, Estudiante, ApiCliente QML) |
| Backup online WAL + restauración real aislada (`SEED_DEMO=false`) | **PASS** | Respaldo online de 48 páginas restaurado en directorio limpio y servido por `rep-server` devolviendo `usuarios=14` |
| Convivencia de modos + `rep-launcher stop` | **PASS** | `ss -ltn` confirmó `0.0.0.0:18130` (servidor) y `127.0.0.1:18131` (escritorio); cierre de escritorio mantuvo vivo al servidor; `stop` cerró limpiamente (`PID=214553`) |
| Verificación empírica `TOKIO_WORKER_THREADS` | **PASS** | Confirmado vía `/proc/<pid>/task/*/comm`: unset=16 workers, `=2`→2 workers, `=4`→4 workers |

---

## 5. Limitaciones Pendientes del Entorno

No se declara validado en un host Ubuntu real lo siguiente (no hay VM Ubuntu ni demonio Docker activo en esta máquina):

1. Ejecución real con `sudo` de `empaquetado/linux/instalar-ubuntu.sh` sobre Ubuntu 22.04/24.04 Desktop y Ubuntu Server (creación de usuario `rep`, `chown root:rep`, `systemd-tmpfiles --create` y `systemctl enable --now rep-server-launcher.service`).
2. Comprobación en vivo de las restricciones de sandboxing de `systemd` (`ProtectSystem=strict`, `UMask=0077`, `MemoryHigh=1G`) y del límite `StartLimitIntervalSec=120` / `StartLimitBurst=5` bajo fallos reales del servicio.
3. Medición de latencia P95/P99 durante respaldos online bajo carga concurrente en un Intel Celeron N4500 físico (2 núcleos / 8 GB RAM) y lanzamiento interactivo de `appRep` desde `rep.desktop` en sesión X11/Wayland.
4. En `rep-cliente` existen archivos ajenos sin seguimiento previos (`.idea/*` y `aqtinstall.log`) que deben excluirse explícitamente al realizar el commit.

---

## 6. Siguiente Paso

Todos los cambios quedan listos, probados y sin commitear en ambos repositorios (`REP` en `feat/rust-migration` y `rep-cliente` en `develop`) a la espera de tu autorización para realizar los commits.
