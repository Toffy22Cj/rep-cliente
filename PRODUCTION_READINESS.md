# Guía de Producción, Recuperación y Mantenimiento — REP

> **Estado actual:** Implementado y probado automáticamente en estación de desarrollo. **NO validado todavía en Ubuntu 26.04.1 LTS ni en hardware físico Intel Celeron N4500.** Ver criterios de liberación al final.

---

## 1. Instalación limpia en Ubuntu 26.04.1 LTS

### Modo Servidor (Ubuntu Server headless)
```bash
sudo ./empaquetado/linux/instalar-ubuntu.sh \
  --mode server \
  --launcher ./rep-launcher \
  --server ./rep-server \
  --updater ./rep-updater \
  --static ./static
```
### Modo Escritorio (con cliente Qt/QML)
```bash
sudo ./empaquetado/linux/instalar-ubuntu.sh \
  --mode desktop \
  --launcher ./rep-launcher \
  --client ./appRep \
  --server ./rep-server \
  --updater ./rep-updater \
  --static ./static
```
*(Nota: `rep-launcher-gui` se compila opcionalmente con `-DREP_BUILD_LAUNCHER_GUI=ON` en escritorio y no es requerido en Ubuntu Server headless.)*

### Habilitar privilegios mínimos de actualización y temporizador
```bash
sudo cp empaquetado/linux/rep-updater-sudoers.example /etc/sudoers.d/rep-updater
sudo chmod 0440 /etc/sudoers.d/rep-updater
sudo visudo -cf /etc/sudoers.d/rep-updater
sudo systemctl enable --now rep-updater.timer
```

---

## 2. Operaciones estándar

| Operación | Comando |
|---|---|
| Estado del servicio | `sudo systemctl status rep-server-launcher.service` |
| Respaldo SQLite online | `sudo -u rep /opt/rep/current/bin/rep-launcher --mode server --config /etc/rep/launcher.conf backup` |
| Verificar actualizaciones | `sudo -u rep-updater /opt/rep/updater/rep-updater --config /etc/rep/update.conf check` |
| Preparar y compilar en staging | `sudo -u rep-updater /opt/rep/updater/rep-updater --config /etc/rep/update.conf prepare` |
| Aplicar en ventana de mantenimiento | `sudo -u rep-updater /opt/rep/updater/rep-updater --config /etc/rep/update.conf apply` |
| Rollback manual de software | `sudo -u rep-updater /opt/rep/updater/rep-updater --config /etc/rep/update.conf rollback` |
| Salir de mantenimiento tras crash | `sudo -u rep-updater /opt/rep/updater/rep-updater --config /etc/rep/update.conf maintenance-off` |

---

## 3. Matriz de recuperación ante interrupciones (11 puntos de fallo y reinicio)

| Punto de interrupción | Estado tras reinicio del equipo (`/run/rep` es `tmpfs`) | Recuperación |
|---|---|---|
| 1. Antes del backup | `current` sin cambios; `staging/tx-*` huérfano | Automática en el próximo `rep-updater` (limpia `staging/tx-*`) |
| 2. Durante el backup | Archivo `.tmp` descartado; BD y backups previos intactos | Automática; servicio arranca normal |
| 3. Tras activar mantenimiento / 4. Durante drenado | Al reiniciar, `/run/rep/maintenance.json` desaparece y el sistema arranca normal con `current` previo. Sin reinicio, el marcador persiste | Sin reinicio: `rep-updater maintenance-off` |
| 5. Tras detener el backend (antes de cambiar `current`) | Al reiniciar, `systemd` arranca `current` previo intacto | Automática |
| 6. Durante intercambio de `current` | `rename()` POSIX es atómico: `current` apunta al release previo o al nuevo completo (nunca a uno parcial) | Si apunta al nuevo y falla: `rep-updater rollback` |
| 7. Durante dry-run de migración | Solo se toca una copia temporal; producción intacta | Automática |
| 8. Durante migración SQLx al arrancar el nuevo backend | Si `rep-server` muere a mitad de migración, SQLx marca `success=0` (dirty) o revierte la transacción; tras reinicio, `rep-server` nuevo fallará al arrancar | Ejecutar `rep-updater rollback` + restaurar backup verificado previo (ver §4) |
| 9. Durante inicio o HealthCheck del nuevo backend | **Crítico tras reinicio:** `/run/rep/maintenance.json` desaparece al reiniciar; si el nuevo release está roto, `systemd` reintenta hasta `StartLimitBurst=5` y queda en `failed`. `/var/lib/rep-updater/state.json` conserva `previousReleaseId` | Consultar `rep-updater status` y ejecutar `sudo -u rep-updater /opt/rep/updater/rep-updater --config /etc/rep/update.conf rollback` |
| 10. Durante `self-update` de `rep-updater` | Release y backend ya están sanos; reemplazo usa `.new` + `fsync` + `rename` conservando `.prev` | Si falla: restaurar `/opt/rep/updater/rep-updater.prev` |
| 11. Durante retirada del marcador | Si reinicia, `tmpfs` limpia el marcador. Sin reinicio, el backend sigue en `503` | Ejecutar `rep-updater maintenance-off` |

---

## 4. Condiciones exactas para restauración de base de datos y migraciones

- **Regla expand-contract:** Toda migración SQLx en `REP/migrations/sqlite/` debe ser **aditiva** (nunca `DROP TABLE`/`DROP COLUMN` destructivo en un solo release) para que el backend anterior siga siendo compatible con el esquema nuevo.
- **Cuándo es segura la restauración automática de SQLite:**
  1. La ventana de mantenimiento estuvo protegida con marcador (`/run/rep/maintenance.json`), garantizando **cero tráfico y cero escrituras de usuarios**.
  2. El backend está **detenido**.
  3. El respaldo supera `SHA-256` y `PRAGMA integrity_check`.
- **Cuándo NO se debe restaurar automáticamente:** En cualquier **rollback manual posterior** cuando el release ya sirvió tráfico (restaurar sobrescribiría notas, asistencias o entregas nuevas). En ese caso se revierte solo el software (`rep-updater rollback`) y cualquier restauración de BD es una decisión explícita del administrador tras detener el servicio:
  ```bash
  sudo systemctl stop rep-server-launcher.service
  sqlite3 /var/backups/rep/<backup>.db "PRAGMA integrity_check;"
  sudo -u rep cp -f /var/backups/rep/<backup>.db /var/lib/rep/datos/rep.db.restore
  sudo -u rep rm -f /var/lib/rep/datos/rep.db-wal /var/lib/rep/datos/rep.db-shm
  sudo -u rep mv -f /var/lib/rep/datos/rep.db.restore /var/lib/rep/datos/rep.db
  sudo chmod 0600 /var/lib/rep/datos/rep.db
  sudo systemctl start rep-server-launcher.service
  ```

---

## 5. Estrategia de firmas y cadena de actualización

1. **Firmas criptográficas:** En producción, activar `verify_signatures=true` en `/etc/rep/update.conf` e importar la llave GPG/SSH del mantenedor en el llavero de `rep-updater`.
2. **Releases versionados:** Etiquetar cada liberación estable en `main` con tags anotados firmados (`git tag -s vX.Y.Z`) y mantener `expectedRemoteUrl` configurado (SSH de solo lectura o HTTPS).
3. **Verificación de artefactos:** Cada release en `/opt/rep/versions/<id>/manifest.json` registra SHA-256 por binario; `ReleaseManager::validateRelease()` valida existencia, permisos ejecutables, SHA-256 y `ldd` (fail-closed) antes de activar.

---

## 6. Metodología de medición en Intel Celeron N4500 (2 hilos / 8 GB RAM / NVMe)

Ejecutar en el equipo objetivo antes de habilitar `rep-updater.timer`:
1. **Compilación limpia e incremental:** medir con `/usr/bin/time -v` (RSS pico en KB, tiempo real y % CPU) tanto `cargo build --release --jobs 2` como `cmake --build --parallel 2`. Verificar que el RSS pico permanezca por debajo de `MemoryMax=4G` (si supera 3.2 GB, reducir `max_jobs=1` en `/etc/rep/update.conf`).
2. **Espacio en disco:** medir `du -sh /opt/rep/staging /opt/rep/versions /var/backups/rep`.
3. **Tiempos operativos:** registrar tiempo de arranque de `rep-server-launcher.service`, tiempo total de `rep-updater apply` y tiempo de `rep-updater rollback`.
4. **Red LAN real (pendiente fuera de sandbox):**
   - Ejecutar `ctest --test-dir build -R tst_descubrimiento --output-on-failure` fuera de sandbox.
   - Validar descubrimiento UDP `47800`/`47801` y mDNS (`_rep._tcp.local.`) entre servidor Ubuntu y al menos dos clientes (escritorio `appRep`, móvil Android y `rep-launcher-gui`), incluyendo cambio de IP y reconexión.

---

## 7. Criterios definitivos para liberar REP en producción

- [ ] Instalación limpia en **Ubuntu 26.04.1 LTS** (sin `--staging-root`) verificando usuarios `rep` y `rep-updater`, `systemd-tmpfiles --create` y `visudo -cf /etc/sudoers.d/rep-updater`.
- [ ] `systemd-analyze verify` en verde para las 3 unidades en Ubuntu real.
- [ ] Prueba real de `prepare` → `apply` → `rollback` → `maintenance-off` en **Intel Celeron N4500** con medición de RAM pico (< `MemoryMax=4G`).
- [ ] `tst_descubrimiento` ejecutada fuera de sandbox + prueba multi-equipo en LAN escolar.
- [ ] `verify_signatures=true` configurado con clave autorizada del mantenedor.
