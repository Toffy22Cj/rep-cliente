# Plan Maestro de Evolución de REP — Seguimiento

Última actualización: 2026-12-23  
Repositorios: `REP` (backend Rust) y `rep-cliente` (cliente Qt/QML, `rep-launcher`, `rep-updater`).

## Estado de las fases

| Fase | Nombre | Estado | Notas / Criterio |
|---|---|---|---|
| **0** | Auditoría y estabilización P0 | **COMPLETADA CON RIESGOS** | P0 cerrados y verificados en código/tests (`48/48` Rust + `11/11` CTest + staging). Validación Ubuntu/systemd real pendiente en Fase 7. |
| **1** | Seguridad y endurecimiento P1 | **COMPLETADA CON RIESGOS** | Hardening en `REP` (JWT pinning, `CAMBIO_CONTRASENA_OBLIGATORIO` en mantenimiento) y `rep-cliente` (sincronización autoritativa `/perfil`, bloqueo `403`, anti-inyección en `GitManager`, fix `CMakeLists.txt`, `ldd` fail-closed, sanitización de descarga). Pendiente validación de permisos multiusuario en Ubuntu real. |
| **2** | Integridad y confiabilidad de datos | **COMPLETADA** | Recuperación automática de `staging/tx-*` huérfanos, `staleLockTime=1h`, pruebas de BD corrupta, escrituras concurrentes WAL, retención de backups y `PRAGMA foreign_keys=ON`. |
| **3** | Rendimiento y optimización (Celeron N4500) | **COMPLETADA CON RIESGOS** | Caché incremental persistente (`staging/cache/{cargo-target,cmake-build}`) conectada en `UpdateManager`, `minFreeDiskMb=2048 MB`, `MemoryHigh=2500M`/`MemoryMax=4G` en `rep-updater.service`. Medición física en Celeron N4500 pendiente en Fase 6/7. |
| **4** | Launcher (`rep-launcher-gui`) y `AdminWindow` | **COMPLETADA** | Implementado `rep-launcher-gui` reutilizando `replaunchercore` (sin tocar `rep-launcher` CLI/headless), `AdminWindow.qml` independiente en `appRep` con servicios/sesión compartidos, y filtro de profesores + recarga en `AssignmentsManagementPage`. |
| **5** | Experiencia de usuario y funcionalidades | **COMPLETADA** | Añadidas confirmaciones de eliminación destructiva, `EmptyState`, `Toast` de éxito/error, accesibilidad (`Accessible.name`) y guarda `sincronizacion.enLinea` en `CourseManagementPage` y `SubjectManagementPage`. |
| **6** | Pruebas integrales y validación real | **COMPLETADA CON RIESGOS** | `52/52` pruebas Rust + `clippy` limpio + `11/11` CTest + `TEST_REPORT.md`. Pendiente ejecución de `tst_descubrimiento` fuera de sandbox y pruebas físicas en LAN/Celeron N4500. |
| **7** | Instalación, despliegue y producción | **COMPLETADA CON RIESGOS** | Instalador unificado, unidades `systemd`, `sudoers` mínimo y `PRODUCTION_READINESS.md` listos. Validación final en Ubuntu 26.04.1 LTS físico pendiente. |
| **8** | Mantenimiento y evolución | **COMPLETADA** | Política de versionado, migraciones *expand-contract*, mantenimiento preventivo, recuperación y seguimiento centralizado documentados en `PRODUCTION_READINESS.md` y `ROADMAP.md`. |

## Matriz de permisos por rol (Fase 1)

| Recurso / Endpoint | Público | `ESTUDIANTE` | `PROFESOR` | `ADMIN` (clave provisional) | `ADMIN` (clave propia) | `rep-updater` (loopback token) |
|---|---|---|---|---|---|---|
| `/actuator/health`, `/api/public/*`, `/api/auth/login` | Sí | Sí | Sí | Sí | Sí | Sí |
| `/api/perfil`, `/api/perfil/contrasena` | No | Sí | Sí | Sí | Sí | No |
| `/api/estudiante/*`, `/api/actividades/*` (resolución) | No | Sí (propio) | No | No (`403`) | No | No |
| `/api/profesor/*`, calificación y asistencia | No | No | Sí (asignaciones propias) | No (`403`) | No | No |
| `/api/admin/*` (usuarios, cursos, materias, asignaciones, horarios, periodos, auditoría) | No | No (`403`) | No (`403`) | No (`403 CAMBIO_CONTRASENA_OBLIGATORIO`) | Sí | No |
| `/api/admin/system/maintenance` | No (`401`) | No (`403`) | No (`403`) | No (`403 CAMBIO_CONTRASENA_OBLIGATORIO`) | Sí | Sí (solo `127.0.0.1`/`::1` + `X-Rep-Maintenance-Token`) |

## Distinción de estado de verificación
- **Implementado y compilado:** Fases 0 y 1 en `REP` y `rep-cliente`.
- **Probado (automatizado):** Suites Rust (`cargo test --offline`, `cargo clippy --all-targets -- -D warnings`) y C++/Qt (`ctest`), más staging de `instalar-ubuntu.sh`.
- **Validado en entorno real:** Pendiente (requiere Ubuntu 26.04.1 LTS real + Intel Celeron N4500).
