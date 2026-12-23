# Reporte Final de Implementación y Hallazgos — REP Update System (Fases 1 a 7)

**Fecha:** 2026-12-22  
**Repositorio:** `/home/carlos/Proyectos/rep-cliente` (rama `develop`)  
**Backend verificado:** `/home/carlos/Proyectos/REP` (rama `feat/rust-migration`, sin modificaciones adicionales)  
**Ejecutables finales compilados:**
- `rep-updater`: `1.1 MB` (solo `libQt6Core.so.6`, `libQt6Network.so.6`, `libsqlite3.so.0` — sin `repcore`/`appRep`/`Qt6Quick`)
- `rep-launcher`: `532 KB`
- `appRep`: `7.8 MB`
- `rep-server`: `13 MB` (Rust release LTO)

---

## 1. Resumen por Fases y Commits

Cada fase fue implementada, validada mediante pruebas automatizadas propias y confirmada en un commit independiente (sin incluir archivos ajenos `.idea/*` ni `aqtinstall.log`):

| Fase | Commit (`develop`) | Módulos entregados | Suite de pruebas |
|---|---|---|---|
| **Fase 1** | `db9dbb9` | `UpdateConfig`, `GitManager`, `ChangeAnalyzer`, CLI inicial `rep-updater`, `docs/UPDATE_SYSTEM.md` | `tst_gitmanager` (**13/13 PASS**) |
| **Fase 2** | `87ef9ff` | `BuildManager` (Cargo + CMake aislados en `staging/`, incrementales, `max_jobs`, disco, `ldd`, SHA-256, cancelación) | `tst_buildmanager` (**9/9 PASS**) |
| **Fase 3** | `1cbb7d0` | `ReleaseManager` (versiones inmutables, carry-forward, verificación SHA-256/`ldd`, symlink atómico `current`, rollback y prune seguro) | `tst_releasemanager` (**3/3 PASS**) |
| **Fase 4** | `3b1a73b` | `DataProtectionManager` (reutiliza `SqliteBackupManager` sin duplicación, SHA-256, dry-run de migraciones sobre copia y aplicación transaccional) | `tst_dataprotection` (**3/3 PASS**) |
| **Fase 5** | `3e49144` | `UpdateManager` (máquina de estados completa, `state.json`/`history.json`, `updater.lock`, rollback por health check) + integración no bloqueante en `rep-launcher` | `tst_updatemanager` (**4/4 PASS**) |
| **Fase 6** | `c603388` | `SelfUpdateManager` (actualización fuera de proceso y recuperable para `rep-launcher` y `rep-updater` con respaldo `.prev` y espera verificada de PID) | `tst_selfupdate` (**5/5 PASS**, 127 ms) |
| **Fase 7** | *(commit actual)* | `rep-updater.service`, `rep-updater.timer`, `rep-updater-sudoers.example`, `rep-tmpfiles.conf`, `instalar-ubuntu.sh --updater`, `CHANGELOG.md`, reporte final | Aceptación integral + 12/12 CTest + 45/45 Rust + 48/48 E2E |

---

## 2. Arquitectura Implementada

```text
rep-updater (CLI: check | verify | prepare | apply | rollback | self-update | status | history | info)
  └── repupdatercore (estática, independiente de repcore y appRep; reutiliza replaunchercore)
        ├── UpdateConfig           ── update.conf (0600, sin secretos), MultiRepo por defecto + Monorepo
        ├── GitManager             ── Git CLI puro (-c core.hooksPath=/dev/null, sin reset --hard, ff-only)
        ├── ChangeAnalyzer         ── Clasificación por componente (excluye android/, qml/movil/ y docs/)
        ├── BuildManager           ── Cargo/CMake en staging/transaction-XXX/, max_jobs, espacio, ldd, SHA-256
        ├── ReleaseManager         ── versions/release-*/ + symlink atómico current + rollback + prune
        ├── DataProtectionManager  ── Reutiliza SqliteBackupManager + dry-run + migraciones transaccionales
        ├── UpdateManager          ── Máquina de estados (21 estados), state.json, history.json, updater.lock
        └── SelfUpdateManager      ── Actualización fuera de proceso de rep-launcher y rep-updater con .prev
```

### Integración con `rep-launcher`
- `ConfigManager` prioriza automáticamente `/opt/rep/current/bin/{rep-server,appRep}` y `/opt/rep/current/share/rep-server/static` cuando existe el enlace simbólico versionado `current`, manteniendo fallback transparente a `/opt/rep/bin/...` y a rutas de desarrollo.
- `LauncherController::scheduleNonBlockingUpdateCheck()` ejecuta `rep-updater check --json` de forma asíncrona **únicamente después de que REP ya está operativo (`Running`)**, con timeout acotado de 15 s y sin interrumpir al usuario ni bloquear arranques offline.

---

## 3. Resultados Completos de Pruebas

| Suite / Validación | Resultado | Tiempo / Evidencia |
|---|---|---|
| `REP` — `cargo clippy --offline --all-targets -- -D warnings` | **PASS** | 0 advertencias |
| `REP` — `cargo test --offline` | **45 / 45 PASS** | 100 % verde |
| `rep-cliente` — `ctest --output-on-failure` (12 suites) | **12 / 12 PASS** | `15.43 s` totales; 0 regresiones en las 5 suites previas + `tst_launcher` (15/15) + 6 nuevas suites del updater |
| `systemd-analyze verify` (`rep-server-launcher.service`, `rep-updater.service`, `rep-updater.timer`) | **3 / 3 PASS** | 0 `Unknown key`, 0 directivas ignoradas |
| `desktop-file-validate rep.desktop` | **PASS** | 0 errores, 0 hints |
| `bash -n instalar-ubuntu.sh` + staging headless `--mode server --updater` | **PASS** | Instaló `/opt/rep/updater/rep-updater`, `/etc/rep/update.conf` (`0640`), `rep-updater.{service,timer}`, `UPDATE_SYSTEM.md`, `/var/lib/rep/update-state` y `/var/log/rep/updater` |
| E2E en vivo (`rep-launcher` + `rep-server` + `e2e_cliente_rust`) | **48 / 48 PASS** | 0 fallos en Descubrimiento HTTP/UDP, Auth, Admin, Profesor, Estudiante y ApiCliente QML |

---

## 4. Hallazgos Reales Detectados y Resueltos Durante la Implementación

1. **Autodetección de topología Monorepo ocultada por valor por defecto (`UpdateConfig.cpp` — Fase 1):**
   - *Hallazgo:* Al leer `ini.value("git/topology", "multirepo")`, un archivo `update.conf` compatible con la Sección 15 (que solo declaraba `repository=/opt/rep/source` sin clave `topology`) recibía siempre `"multirepo"` como valor por defecto y nunca entraba en el modo monorepo.
   - *Solución:* Comprobar explícitamente `ini.contains("git/topology")` antes de aplicar el fallback a `Monorepo` cuando existe `git/repository` sin claves multi-repo. Cubierto en `tst_gitmanager::persistenciaUpdateConfigYSeguridad`.

2. **Clasificación de transportes Git bloqueados por política de seguridad (`GitManager.cpp` — Fase 1):**
   - *Hallazgo:* Al endurecer `GIT_ALLOW_PROTOCOL=https:ssh:git` (bloqueando `http://` en texto plano y transportes arbitrarios `ext::`), `git fetch` fallaba con `transport 'http' not allowed`, clasificándose inicialmente como `CommandError` genérico en vez de `InvalidRemote`.
   - *Solución:* Clasificación explícita de `transport ... not allowed` como `GitStatus::InvalidRemote`, manteniendo `http://` bloqueado y validando `NoConnection` con `https://127.0.0.1:1/rep.git`.

3. **Atrapamiento de `SIGTERM` en scripts Bash con `sleep` en primer plano (`tst_selfupdate.cpp` — Fase 6):**
   - *Hallazgo:* En la primera corrida de `tst_selfupdate`, el test tardó `8.14 s` porque un script Bash con `sleep 30` en primer plano no ejecuta `trap TERM` hasta que termina `sleep`, provocando que `SelfUpdateManager` esperara el timeout completo y escalara a `SIGKILL`.
   - *Solución:* Usar `sleep 30 & wait $!` en el proceso simulado redujo el tiempo total de `tst_selfupdate` de `8.12 s` a **`127 ms`**, verificando cierre limpio inmediato por `SIGTERM`.

4. **Advertencia `-Wunused-result` en `QFile::open` (`tst_releasemanager.cpp` — Fase 3):**
   - *Hallazgo:* GCC 16 reportó advertencia `nodiscard` al ignorar el retorno de `f.open(...)` en un helper de test.
   - *Solución:* Comprobación explícita `if (f.open(...))`; el árbol completo compila con **0 advertencias**.

---

## 5. Hallazgos Operativos Abiertos y Limitaciones del Entorno

Estos puntos **no son errores de código**, sino condiciones reales que deben tenerse presentes antes de activar actualizaciones automáticas en producción:

1. **Desalineación actual de ramas respecto a `origin/main` (Hallazgo operativo importante):**
   - La especificación fija `branch=main` en `update.conf`. Sin embargo, hoy:
     - El backend Rust migrado está en `REP` rama **`feat/rust-migration`** (aún no fusionada en `origin/main`).
     - `rep-launcher` y `rep-updater` están en `rep-cliente` rama **`develop`** (aún no fusionada en `origin/main`).
   - *Acción requerida:* Fusionar `feat/rust-migration` → `main` en `REP` y `develop` → `main` en `rep-cliente` (y proteger `main` con revisión/firmas) antes de apuntar despliegues de producción a `origin/main`.

2. **Recompilación real de `rep-server` en Intel Celeron N4500 (2 núcleos / 8 GB RAM) sin validar en silicio físico:**
   - Según la Sección 17, las pruebas en el equipo de desarrollo (AMD Ryzen 7 7730U / 16 hilos / 16 GB RAM) **no sustituyen** la validación de tiempos de compilación Cargo (`opt-level=3`, `lto="thin"`) y consumo de RAM/swap en un Celeron N4500 real.
   - En un Celeron N4500 de 8 GB, `cargo build --release` con `lto="thin"` puede tardar varios minutos y requerir `max_jobs=1` o `max_jobs=2` + `CARGO_TARGET_DIR` persistente para evitar picos de memoria. Por esta razón `automatic_activation` permanece en `false` por defecto y `rep-updater.service` aplica `Nice=15`, `IOSchedulingClass=idle` y `MemoryHigh=1G`.

3. **Despliegue real en Ubuntu con `systemd` y usuarios reales `rep` / `rep-updater`:**
   - Al no disponer de una VM Ubuntu ni del demonio Docker en esta estación, `instalar-ubuntu.sh` se validó mediante `--staging-root` (sin `useradd`/`chown`/`systemctl enable`). Queda pendiente la prueba de aceptación final en Ubuntu 22.04/24.04 real verificando permisos cruzados entre `rep`, `rep-updater`, `rep-updater-sudoers.example` y la activación del temporizador `rep-updater.timer`.

4. **Verificación criptográfica de commits (`verify_signatures`):**
   - El soporte `git verify-commit` está implementado en `GitManager` y configurable en `update.conf`, pero viene en `false` por defecto hasta que se importe la llave GPG/SSH de confianza del mantenedor en el llavero del usuario `rep-updater`.

5. **Modo de compilación Cargo offline vs acceso a crates.io:**
   - Si una actualización introduce nuevas dependencias en `Cargo.toml`/`Cargo.lock`, `cargo build --release --locked` requerirá acceso a red durante la fase de compilación (o un caché/vendor local de crates). Si no hay Internet, `allow_offline=true` garantiza que REP siga operando sin interrupciones con la versión actual.
