# REP Update System — Arquitectura y Guía Operativa (Fases 1 a 7)

`rep-updater` es un ejecutable independiente dentro de `rep-cliente/updater/` (`repupdatercore` + `rep-updater`), desacoplado de `repcore` y `appRep`, que implementa el sistema de actualizaciones de REP basado exclusivamente en **Git puro mediante Git CLI** (sin GitHub API ni servicios de terceros).

---

## 1. Estado del plan por fases (Sección 18)

| Fase | Entregable | Estado |
|---|---|---|
| **1** | `GitManager` + `UpdateConfig` + `ChangeAnalyzer` + `tst_gitmanager` | **Completada (`db9dbb9`)** |
| **2** | `BuildManager` (Cargo + CMake aislados en staging) + `tst_buildmanager` | **Completada (`87ef9ff`)** |
| **3** | `ReleaseManager` (versiones inmutables, activación atómica y rollback) + `tst_releasemanager` | **Completada (`1cbb7d0`)** |
| **4** | `DataProtectionManager` (reutilizando `SqliteBackupManager` + migraciones dry-run) + `tst_dataprotection` | **Completada (`3b1a73b`)** |
| **5** | `UpdateManager` + integración no bloqueante con `rep-launcher` + `tst_updatemanager` | **Completada (`3e49144`)** |
| **6** | `SelfUpdateManager` (actualización recuperable de Launcher y Updater) + `tst_selfupdate` | **Completada (`c603388`)** |
| **7** | Empaquetado Ubuntu (`systemd` service/timer, `sudoers`), aceptación y `REPORTE_UPDATE_SYSTEM.md` | **Completada (pendiente aceptación en Ubuntu/Celeron físico)** |

---

## 2. Arquitectura de Fase 1

```text
rep-updater (updater/main.cpp · CLI: check | verify | info | --save-config)
  └── repupdatercore (biblioteca estática independiente · Qt6::Core + replaunchercore)
        ├── UpdateConfig     ── Carga/guardado atómico (0600) de update.conf, soporte MultiRepo y Monorepo
        ├── GitManager       ── Git CLI endurecido (sin hooks, sin prompts, sin reset --hard, sin cambio de rama)
        └── ChangeAnalyzer   ── Clasificación precisa de cambios por componente (excluye móvil y docs)
```

### Aislamiento de dependencias
`rep-updater` enlaza únicamente `libQt6Core.so.6`, `libQt6Network.so.6` y `libsqlite3.so.0` (a través de `replaunchercore` para reutilizar `LogManager`, `ConfigManager`, `SqliteBackupManager` y `BackendMonitor` sin duplicar código). No depende de `repcore`, `appRep`, `Qt6Quick` ni `QtKeychain`.

---

## 3. Topologías de repositorio soportadas (`UpdateConfig`)

### Multi-Repo (por defecto — coincide con los repositorios reales actuales)
```ini
[git]
topology=multirepo
remote=origin
branch=main
fetch_timeout=120
verify_signatures=false
backend_repository=/opt/rep/source/backend
backend_remote_url=git@github.com:Toffy22Cj/REP.git
client_repository=/opt/rep/source/cliente
client_remote_url=git@github.com:Toffy22Cj/rep-cliente.git

[update]
enabled=true
check_on_start=true
allow_offline=true
automatic_build=true
automatic_activation=false

[build]
max_jobs=2
build_backend=true
build_desktop=true
build_launcher=true
build_updater=true
build_mobile=false
```

### Monorepo (compatible con la Sección 4 y 15)
Si `update.conf` define `topology=monorepo` o únicamente `repository=/opt/rep/source`, `UpdateConfig` selecciona automáticamente el modo monorepo (`/opt/rep/source/{backend,cliente,launcher,updater,docs}`).

---

## 4. Garantías de seguridad en `GitManager`

Cada invocación de `git` CLI aplica:
1. **`-c core.hooksPath=/dev/null`:** bloquea completamente la ejecución de hooks del repositorio (verificado en pruebas con un hook `post-merge` malicioso).
2. **`GIT_TERMINAL_PROMPT=0` y `GIT_ASKPASS=`:** nunca se bloquea esperando entrada interactiva.
3. **`GIT_ALLOW_PROTOCOL=https:ssh:git`:** rechaza transportes inseguros o arbitrarios como `http://` o `ext::` (solo permite `file` cuando `expectedRemoteUrl` apunta explícitamente a una ruta local de pruebas).
4. **Protección del repositorio local:** verifica existencia, `.git`, `rev-parse --is-inside-work-tree`, `HEAD^{commit}`, `git fsck --connectivity-only`, URL exacta del remoto, rama fija (`main`, nunca cambia de rama automáticamente) y `git status --porcelain` vacío.
5. **Sin `git reset --hard`:** las divergencias (`HEAD` no es ancestro de `origin/main`) se reportan como `REF_CONFLICT` preservando intacto el historial local. La sincronización usa exclusivamente `git merge --ff-only` tras revalidar `HEAD`, y la preparación de staging usa `git archive <commit>` para garantizar compilaciones sobre el commit exacto.
6. **Validación opcional de firmas:** `verify_signatures=true` exige `git verify-commit <remoteCommit>`.

---

## 5. Reglas de clasificación de cambios (`ChangeAnalyzer`)

| Archivos modificados | Acción determinada |
|---|---|
| `src/`, `Cargo.toml`, `Cargo.lock`, `static/` (en `backend`) | `rebuildBackend = true` |
| `migrations/` (en `backend`) | `runMigrations = true` + `rebuildBackend = true` |
| `api/`, `core/`, `models/`, `viewmodels/`, `qml/pages/`, `qml/components/`, `qml/theme/`, `qml/Main.qml`, `main.cpp` | `rebuildDesktopClient = true` |
| `launcher/` | `selfUpdateLauncher = true` (y `selfUpdateUpdater = true` si afecta módulos compartidos de `replaunchercore`) |
| `updater/` | `selfUpdateUpdater = true` |
| `shared/`, `contracts/` | `sharedContractChanged = true` + `rebuildBackend = true` + `rebuildDesktopClient = true` |
| `android/`, `qml/movil/`, `docs/ANDROID.md` | `mobileChanged = true` — **0 reconstrucciones automáticas** |
| `docs/`, `*.md`, `LICENSE` | `docsOnly = true` — **0 reconstrucciones** |

---

## 6. Uso CLI Completo

```bash
# Ver configuración efectiva y repositorios administrados
rep-updater info

# Verificar integridad local de los repositorios (sin red)
rep-updater verify

# Consultar origin/main y calcular impacto de componentes (texto o JSON)
rep-updater check
rep-updater check --json
rep-updater --config /etc/rep/update.conf check --json

# Preparar y compilar en staging sin activar la nueva versión
rep-updater --config /etc/rep/update.conf prepare

# Aplicar actualización completa (backup + migraciones + activación atómica + health check + rollback si falla)
rep-updater --config /etc/rep/update.conf --health-url http://127.0.0.1:8080 apply

# Consultar último estado, historial de transacciones o ejecutar rollback manual
rep-updater --config /etc/rep/update.conf status
rep-updater --config /etc/rep/update.conf history
rep-updater --config /etc/rep/update.conf rollback

# Actualización fuera de proceso de rep-launcher o rep-updater con respaldo .prev
rep-updater self-update --candidate /opt/rep/staging/.../rep-launcher --target /opt/rep/bin/rep-launcher --sha256 <hash>

# Guardar update.conf inicial (permisos 0600, sin secretos)
rep-updater --save-config
```

### Códigos de salida de `rep-updater check`
- `0`: Sin actualizaciones (`NO_UPDATES`)
- `10`: Actualización disponible (`UPDATE_AVAILABLE`)
- `20`: Sin conexión (`NO_CONNECTION` — REP continúa offline con la versión instalada)
- `21`: Modificaciones locales inesperadas (`LOCAL_CHANGES`)
- `22`: Historial divergente (`REF_CONFLICT`)
- `23`: Remoto/rama inválida, repositorio ausente/corrupto o firma inválida
- `24`: Error de autenticación (`AUTH_ERROR`)

---

## 7. Pruebas automatizadas de Fase 1 (`tst_gitmanager`)

Ejecución:
```bash
cmake -S . -B build -DREP_BUILD_TESTS=ON -DREP_BUILD_LAUNCHER=ON -DREP_BUILD_UPDATER=ON
cmake --build build --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
```

Cobertura en `tests/tst_gitmanager.cpp` (usando repositorios Git bare reales en directorios temporales, 100 % offline):
1. Repositorio existente sin actualizaciones (`NO_UPDATES`).
2. Repositorio inexistente o sin `.git` (`REPO_MISSING`).
3. Sin conexión remota (`NO_CONNECTION`) y rechazo de transporte `http://` (`INVALID_REMOTE`).
4. Nuevos commits con archivos añadidos, modificados y renombrados (`UPDATE_AVAILABLE` + análisis de impacto).
5. Modificaciones locales rastreadas y sin seguimiento (`LOCAL_CHANGES`, preservando intactos los archivos locales).
6. Remoto incorrecto (`INVALID_REMOTE`) y rama incorrecta (`WRONG_BRANCH`, sin cambio automático de rama).
7. Conflicto de referencias / historial divergente (`REF_CONFLICT`, sin `git reset --hard`).
8. Repositorio corrupto (`REPO_CORRUPTED`).
9. Exportación inmutable vía `git archive`, avance controlado `merge --ff-only` y bloqueo de hooks maliciosos (`core.hooksPath=/dev/null`).
10. Reglas completas de `ChangeAnalyzer` en MultiRepo y Monorepo (incluyendo exclusión estricta de móvil y documentación).
11. Persistencia atómica (`0600`) de `UpdateConfig`, compatibilidad con INI monorepo y rechazo de path traversal.
