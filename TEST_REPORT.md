# Reporte de Pruebas Integrales — REP (Fase 6)

**Fecha:** 2026-12-23  
**Entorno de ejecución:** Estación de desarrollo Linux (GCC 16.2.1 / Qt 6.12.1 / Rust 2024).

## 1. Backend Rust (`REP`)

| Suite | Resultado | Cobertura |
|---|---|---|
| `admin_usuario_tests` | **4 / 4 PASS** | Login web `JSESSIONID`, `/actuator/health`, auditoría, creación estudiante/profesor |
| `api_error_contract_tests` | **10 / 10 PASS** | Contratos de error JSON, validaciones TI/CC, roles, conflictos |
| `concurrency_and_endpoints_tests` | **2 / 2 PASS** | Concurrencia HTTP, reportes PDF/Excel/CSV |
| `data_integrity_tests` | **1 / 1 PASS** | 20 escrituras concurrentes WAL + `PRAGMA foreign_keys=ON` + `checkpoint()` |
| `maintenance_and_migrations` | **6 / 6 PASS** | Adopción SQLx (nueva, pre-SQLx, parcial, desconocida, índice/FK faltante, checksum/dirty), estrés concurrente de `MaintenanceGate` (64 tareas + `abort()`), marcador persistente, pinning JWT y bloqueo de mantenimiento con clave provisional |
| `perfil_y_notas_tests` | **3 / 3 PASS** | Boletín PDF, Excel, ETag, invalidación de tokens al cambiar contraseña |
| `periodos_horario_asistencia_tests` | **3 / 3 PASS** | Decreto 1290, horarios sin cruces, asistencia |
| `preguntas_y_material_tests` | **2 / 2 PASS** | Preguntas, opciones, material de estudio |
| `red_y_primer_acceso_tests` | **4 / 4 PASS** | Descubrimiento UDP, primer acceso, bloqueo `429` |
| `security_regression_tests` | **6 / 6 PASS** | Aislamiento entre roles/estudiantes, cuenta desactivada, rol falsificado |
| `unit_domain_tests` | **11 / 11 PASS** | Dominio, BCrypt, SVG/path-traversal, `SERVER_HOST` |
| **Total `cargo test --offline`** | **52 / 52 PASS** | 0 fallos, 0 ignorados |
| `cargo clippy --offline --all-targets -- -D warnings` | **PASS** | 0 advertencias |
| `rep-server --migrate-only` (SQLite real en `/tmp`) | **PASS** | `version=1, description=init, success=1` en `_sqlx_migrations` |

## 2. Cliente, Launcher y Updater (`rep-cliente`)

| Suite CTest | Resultado | Tiempo |
|---|---|---|
| `tst_preguntamodel` | **PASS** | 0.04 s |
| `tst_almacenlocal` | **PASS** | 0.04 s |
| `tst_sincronizacion` | **PASS** | 0.11 s |
| `tst_httpclient` (incluye bloqueo `403 CAMBIO_CONTRASENA_OBLIGATORIO`) | **PASS** | 0.05 s |
| `tst_launcher` | **PASS** | 4.33 s |
| `tst_gitmanager` (incluye anti-inyección opciones Git y `CMakeLists.txt`) | **PASS** | 2.22 s |
| `tst_buildmanager` | **PASS** | 2.04 s |
| `tst_releasemanager` | **PASS** | 0.13 s |
| `tst_dataprotection` (dry-run SQLx, corrupción, WAL concurrente, retención) | **PASS** | 0.09 s |
| `tst_updatemanager` (apply, rollback + BD, marcador, self-update, manual rollback) | **PASS** | 9.83 s |
| `tst_selfupdate` | **PASS** | 0.10 s |
| `tst_descubrimiento` | **Excluida en sandbox** | Bloqueada por restricción de red UDP del sandbox; debe ejecutarse fuera del sandbox en red local |
| **Total ejecutado (`ctest -E tst_descubrimiento`)** | **11 / 11 PASS** | **18.98 s** |

## 3. Artefactos compilados (tamaños verificados)
- `build/rep-launcher`: `532 KB` (CLI/headless, sin Qt Quick)
- `build/rep-launcher-gui`: `814 KB` (centro de control gráfico reutilizando `replaunchercore`)
- `build/rep-updater`: `1.1 MB`
- `build/appRep`: `7.9 MB` (con `MainWindow` + `AdminWindow` independiente)

## 4. Validaciones pendientes en entorno real
1. Ejecución de `tst_descubrimiento` y comunicación multi-equipo en LAN real (UDP + mDNS).
2. Instalación limpia, permisos reales (`rep` / `rep-updater`), `visudo -c` y `systemd` en **Ubuntu 26.04.1 LTS**.
3. Benchmark real de compilación y carga en **Intel Celeron N4500 (2 hilos / 8 GB RAM / NVMe)**.
