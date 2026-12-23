# REP Launcher (`rep-launcher`)

`rep-launcher` es un ejecutable independiente en C++17 / Qt 6 dentro del repositorio `rep-cliente`, responsable de administrar de forma segura, determinista y eficiente el ciclo de vida del backend Rust (`rep-server`) y del cliente de escritorio Qt 6 / QML (`appRep`) en Ubuntu Desktop y Ubuntu Server (incluyendo equipos de recursos acotados como Intel Celeron N4500 de 2 núcleos y 8 GB de RAM).

---

## 1. Arquitectura implementada

`rep-launcher` está completamente desacoplado de `repcore` y `appRep`: no enlaza `Qt6::Quick`, `Qt6::QuickControls2` ni `QtKeychain`. Solo enlaza `Qt6::Core`, `Qt6::Network` y `SQLite::SQLite3` para minimizar su consumo de memoria y tiempo de arranque.

```text
rep-launcher (launcher/main.cpp · CLI + puente POSIX SIGINT/SIGTERM)
  └── replaunchercore (biblioteca estática independiente)
        ├── LauncherController   ── Máquina de estados, QLockFile por modo, status/stop/backup
        ├── ConfigManager        ── Perfil de hardware adaptativo, launcher.conf, rutas absolutas, 0700/0600
        ├── BackendMonitor       ── Verificación dual HTTP: /actuator/health + /api/public/servidor
        ├── ProcessManager       ── QProcess con propiedad estricta, SIGTERM→SIGKILL, validación /proc/<pid>
        ├── SqliteBackupManager  ── API oficial sqlite3_backup (online WAL y frío) + PRAGMA integrity_check
        └── LogManager           ── Logs rotados por tamaño con sanitización de tokens/secretos/contraseñas
```

### Adaptabilidad automática al hardware del equipo
`ConfigManager` detecta los recursos reales del PC anfitrión (`/proc/meminfo`, `/proc/cpuinfo`, `QThread::idealThreadCount()`) y ajusta los valores por defecto (siempre sobreescribibles en `launcher.conf` o por CLI):

| Perfil (`tier`) | Criterio de detección | `TOKIO_WORKER_THREADS` | Intervalo health check | Timeout arranque | Timeout apagado | Rotación logs |
|---|---|---:|---:|---:|---:|---|
| `low` (p. ej. Celeron N4500) | ≤ 2 hilos o ≤ 8 GB RAM | 2 | 250 ms | 15 000 ms | 8 000 ms | 5 MB × 3 |
| `medium` | ≤ 4 hilos o ≤ 16 GB RAM | 2–4 | 200 ms | 12 000 ms | 6 000 ms | 8 MB × 4 |
| `high` | > 4 hilos y > 16 GB RAM | 2–8 | 150 ms | 10 000 ms | 5 000 ms | 10 MB × 5 |

---

## 2. Flujo de ejecución y verificación de identidad

1. **Bloqueo anti-duplicados:** adquiere un `QLockFile` separado por modo (`desktop.lock` o `server.lock`).
2. **Resolución de rutas absolutas:** nunca depende del directorio de trabajo (`cwd`). Resuelve `rep-server`, `appRep`, `static/` (`STATIC_DIR`), `REP_HOME`, backups, logs y runtime.
3. **Verificación dual de backend existente (`BackendMonitor`):**
   - Consulta `GET /actuator/health` (`HTTP 200` y `{"status":"UP"}`).
   - Consulta `GET /api/public/servidor` (`HTTP 200` y `{"rep":"servidor","id":"..."}`).
   - Si el puerto responde HTTP pero **no** corresponde a REP, aborta con código `4` (`ForeignPortConflict`) sin tocar el servicio ajeno.
4. **Inicio condicional de `rep-server`:**
   - Solo se inicia si el puerto no tiene ya un backend REP saludable.
   - Si ya había un backend REP sano en el puerto, el launcher marca `backendOwned = false` y **jamás** lo detiene al salir.
5. **Espera con timeout y detección temprana de fallos:** sondea hasta recibir `RepHealthy`, detectando caída temprana del proceso hijo o vencimiento de `startup_timeout_ms`.
6. **Inicio de `appRep`:** inyecta `REP_API_URL=http://127.0.0.1:<puerto>/api` en el entorno del proceso hijo (aprovechando la prioridad nativa de `ApiConfig::baseUrl()` sin modificar `QSettings`).
7. **Cierre ordenado:** `SIGINT`/`SIGTERM` (puente `socketpair` + `QSocketNotifier`) detienen primero `appRep` y luego `rep-server` solo si `backendOwned == true` (`SIGTERM` permite a `rep-server` ejecutar `PRAGMA wal_checkpoint(TRUNCATE)`).

---

## 3. Modos de funcionamiento

| Característica | **Modo Escritorio** (`--mode desktop`) | **Modo Servidor** (`--mode server`) |
|---|---|---|
| Enlace HTTP (`SERVER_HOST`) | `127.0.0.1` (solo loopback; cualquier IP no-loopback se bloquea salvo `--allow-non-loopback-desktop`) | `0.0.0.0` (o IP configurada) |
| Descubrimiento LAN (UDP/mDNS/Hotspot) | Desactivado (`false`) | Activado (`true`) |
| Inicio de `appRep` | Obligatorio | No por defecto (opcional `--with-client`, totalmente desacoplado) |
| Cierre del backend al cerrar `appRep` | Solo si este launcher inició el backend (`owned=true`) | **Nunca** (independiente de la GUI) |
| Supervisión / reinicio automático | Sesión interactiva de usuario | Delegada a **`systemd`** (`Restart=on-failure`, sin bucle redundante interno) |
| Lock y estado | `desktop.lock` | `server.lock` + `server.state` (`0600`) |

### Comandos CLI

```bash
# Modo escritorio (por defecto)
rep-launcher
rep-launcher --mode desktop --port 8080

# Modo servidor (pensado para systemd)
rep-launcher --mode server --config /etc/rep/launcher.conf start

# Diagnóstico de hardware y rutas resueltas
rep-launcher info
rep-launcher --mode server --config /etc/rep/launcher.conf info

# Estado y apagado verificado del servicio (detecta /etc/rep/launcher.conf automáticamente si es legible)
rep-launcher status
rep-launcher stop

# Respaldo SQLite oficial (online WAL si está activo para ese data_dir, o en frío con verificación previa)
rep-launcher backup

# Uso avanzado: exponer explícitamente en modo escritorio (requiere flag documentado)
rep-launcher --mode desktop --host 192.168.1.50 --allow-non-loopback-desktop start

# Guardar configuración persistente (sin credenciales ni secretos)
rep-launcher --mode server --port 8080 --save-config
```

---

## 4. Seguridad y persistencia

- **Sin credenciales en texto plano:** `launcher.conf` no almacena contraseñas, `JWT_SECRET` ni tokens.
- **Permisos POSIX estrictos:** `0700` en directorios de datos (`REP_HOME`, `datos/`, `uploads/`), respaldos, logs y runtime; `0600` en `rep.db*`, `jwt.secret`, `servidor.id`, `launcher.conf`, `server.state`, archivos de log y respaldos `.db`.
- **Logs sanitizados:** `LogManager::sanitize()` enmascara `Authorization: Bearer ...`, tokens JWT compactos, claves `password`/`contraseña`/`secret`/`token` y líneas de contraseña provisional.
- **Respaldo SQLite oficial (`SqliteBackupManager`):**
  - Nunca realiza copias crudas de archivos de una base activa.
  - Utiliza `sqlite3_backup_init` / `sqlite3_backup_step` (bloques de 64 páginas para no bloquear escrituras en WAL sobre Celeron N4500) / `sqlite3_backup_finish`.
  - En modo en frío valida `PRAGMA integrity_check` antes y después; en modo online valida integridad del respaldo generado, ejecuta `fsync` y promueve el archivo de forma atómica (`rename`) con permisos `0600`.
- **Control verificado de procesos:** `status` y `stop` validan `PID`, `starttime` en `/proc/<pid>/stat` (inmune a reciclaje de PID) y el binario real en `/proc/<pid>/exe` o `/proc/<pid>/cmdline` antes de enviar `SIGTERM`.

---

## 5. Compilación y pruebas automatizadas

### Requisitos en Ubuntu (22.04 / 24.04+)
```bash
sudo apt install build-essential cmake ninja-build pkg-config \
  qt6-base-dev qt6-declarative-dev libqt6keychain1 qt6-keychain-dev \
  libsqlite3-dev
```

### Compilación
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DREP_BUILD_LAUNCHER=ON -DREP_BUILD_TESTS=ON
cmake --build build --parallel
```
Esto genera:
- `build/appRep` (cliente gráfico Qt 6 / QML)
- `build/rep-launcher` (ejecutable independiente del launcher)

### Ejecución de pruebas automatizadas
```bash
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
```
La suite `tst_launcher` verifica de forma determinista:
1. Inicio correcto en modo escritorio, variables de entorno inyectadas (`SERVER_HOST=127.0.0.1`, `REP_API_URL`, `STATIC_DIR`, `REP_HOME`) y cierre ordenado (`SIGTERM`).
2. Backend no disponible (ejecutable inexistente).
3. Timeout del health check con terminación limpia del backend colgado.
4. Backend REP ya activo (reutilización con `owned=false` sin detenerlo al cerrar `appRep`).
5. Conflicto con servicio HTTP ajeno en el puerto (`ForeignPortConflict`).
6. Fallo al iniciar el cliente con rollback ordenado del backend propio.
7. Cierre inesperado del backend durante la ejecución (`BackendCrashed`).
8. Prevención de instancias duplicadas (`QLockFile`).
9. Modo servidor independiente de GUI, `status`, rechazo de `server.state` manipulado y apagado controlado.
10. Adaptación al hardware (Celeron N4500 vs workstation), persistencia de `launcher.conf` (`0600`), sanitización de logs y respaldo SQLite oficial (online WAL y en frío) con verificación de integridad y retención.
11. Backend REP degradado (`HTTP 503`): no inicia un duplicado ni toca el proceso existente (`ExitCode::BackendUnhealthy`).
12. Aislamiento de `performBackup()` por `data_dir` compartiendo `runtimeDir` y validación previa en frío sobre bases corruptas.
13. Prioridad automática de `/etc/rep/launcher.conf` en Modo Servidor (manteniendo `--config` y sin afectar Modo Escritorio) y restricción estricta a loopback en Modo Escritorio.

---

## 6. Estructura de instalación en Ubuntu

```text
/opt/rep/                             # root:root (0755)
├── bin/
│   ├── rep-launcher                  # Ejecutable independiente (0755)
│   ├── appRep                        # Cliente Qt 6 / QML (0755, solo si se instala GUI)
│   └── rep-server                    # Backend Rust (0755)
└── share/
    ├── rep-server/static/            # Panel web administrativo (solo lectura)
    ├── doc/rep/LAUNCHER.md           # Documentación instalada localmente (0644)
    └── icons/rep-cliente.png         # Solo si se instala cliente gráfico

/etc/rep/                             # root:rep (0750)
└── launcher.conf                     # root:rep (0640, solo lectura para el servicio, sin secretos)
/var/lib/rep/                         # rep:rep (0700) — REP_HOME institucional
├── datos/rep.db                      # Base de datos SQLite WAL (0600)
├── uploads/                          # Material de estudio y adjuntos
├── jwt.secret                        # Secreto JWT autogenerado (0600)
└── servidor.id                       # UUID permanente del servidor (0600)
/var/backups/rep/                     # rep:rep (0700) — Respaldos SQLite verificados (0600)
/var/log/rep/                         # rep:rep (0700) — Logs sanitizados y rotados
/run/rep/                             # rep:rep (0700) — server.lock y server.state
/usr/lib/tmpfiles.d/rep.conf          # Garantiza creación de directorios en arranque
/etc/systemd/system/rep-server-launcher.service
/usr/share/applications/rep.desktop   # Solo en instalación con cliente gráfico
```

### Instalación rápida

**Ubuntu Server (headless, sin cliente gráfico ni QtQuick):**
```bash
sudo ./empaquetado/linux/instalar-ubuntu.sh \
  --mode     server \
  --launcher ./build/rep-launcher \
  --server   ../REP/target/release/rep-server \
  --static   ../REP/static
```

**Ubuntu Desktop (o servidor con interfaz gráfica):**
```bash
sudo ./empaquetado/linux/instalar-ubuntu.sh \
  --mode     desktop \
  --launcher ./build/rep-launcher \
  --client   ./build/appRep \
  --server   ../REP/target/release/rep-server \
  --static   ../REP/static
```

El instalador verifica previamente mediante `ldd` las dependencias dinámicas (`libQt6Core.so.6`, `libQt6Network.so.6`, `libsqlite3.so.0`, más librerías gráficas únicamente cuando se pasa `--client`) y detiene la instalación con instrucciones exactas de `apt` si falta algún paquete. Para pruebas aisladas sin permisos de `root`, admite `--staging-root <directorio>`.

---

## 7. Procedimiento de actualización y recuperación

### Actualización segura (sin pérdida de datos)
1. El script `instalar-ubuntu.sh` detecta si `rep-server-launcher.service` está activo:
   - Ejecuta `rep-launcher --mode server --config /etc/rep/launcher.conf backup` (respaldo SQLite online verificado).
   - Detiene el servicio con `systemctl stop` (`SIGTERM` → `PRAGMA wal_checkpoint(TRUNCATE)`).
   - Conserva copia `.prev` de cada binario (`rep-launcher.prev`, `appRep.prev`, `rep-server.prev`) y de `static.prev`.
   - Reemplaza los binarios de forma atómica (`install` + `mv`) y reinicia el servicio.
2. Verifica estado tras actualizar:
   ```bash
   sudo -u rep rep-launcher --config /etc/rep/launcher.conf status
   systemctl status rep-server-launcher.service
   ```

### Recuperación / Rollback de emergencia
1. Detener el servicio:
   ```bash
   sudo systemctl stop rep-server-launcher.service
   ```
2. **Rollback de binarios** (si la nueva versión presenta problemas):
   ```bash
   for b in rep-launcher appRep rep-server; do
     sudo mv -f /opt/rep/bin/${b}.prev /opt/rep/bin/${b}
   done
   sudo rm -rf /opt/rep/share/rep-server/static
   sudo mv /opt/rep/share/rep-server/static.prev /opt/rep/share/rep-server/static
   ```
3. **Restauración de base de datos SQLite desde respaldo verificado**:
   ```bash
   # Validar integridad del respaldo elegido
   sudo -u rep sqlite3 /var/backups/rep/rep-backup-YYYYMMDD-HHMMSS.db "PRAGMA integrity_check;"

   # Retirar archivos WAL/SHM antiguos y restaurar atómicamente con permisos 0600
   sudo rm -f /var/lib/rep/datos/rep.db-wal /var/lib/rep/datos/rep.db-shm
   sudo install -m 0600 -o rep -g rep \
     /var/backups/rep/rep-backup-YYYYMMDD-HHMMSS.db /var/lib/rep/datos/rep.db
   ```
4. Iniciar y comprobar:
   ```bash
   sudo systemctl start rep-server-launcher.service
   sudo -u rep rep-launcher --config /etc/rep/launcher.conf status
   ```
