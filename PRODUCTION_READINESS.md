# Guía de Producción, Recuperación y Mantenimiento — REP (Fases 7 y 8)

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
### Habilitar privilegios mínimos de actualización y temporizador
```bash
sudo cp empaquetado/linux/rep-updater-sudoers.example /etc/sudoers.d/rep-updater
sudo chmod 0440 /etc/sudoers.d/rep-updater
sudo visudo -cf /etc/sudoers.d/rep-updater
sudo systemctl enable --now rep-updater.timer
```

## 2. Operaciones estándar de mantenimiento

| Operación | Comando |
|---|---|
| Estado del servicio | `sudo systemctl status rep-server-launcher.service` |
| Respaldo SQLite online | `sudo -u rep /opt/rep/current/bin/rep-launcher --mode server --config /etc/rep/launcher.conf backup` |
| Verificar actualizaciones | `sudo -u rep-updater /opt/rep/updater/rep-updater --config /etc/rep/update.conf check` |
| Preparar y compilar en staging | `sudo -u rep-updater /opt/rep/updater/rep-updater --config /etc/rep/update.conf prepare` |
| Aplicar en ventana de mantenimiento | `sudo -u rep-updater /opt/rep/updater/rep-updater --config /etc/rep/update.conf apply` |
| Rollback manual de software | `sudo -u rep-updater /opt/rep/updater/rep-updater --config /etc/rep/update.conf rollback` |
| Salir de mantenimiento tras crash | `sudo -u rep-updater /opt/rep/updater/rep-updater --config /etc/rep/update.conf maintenance-off` |

## 3. Procedimiento de recuperación ante fallos

1. **El nuevo release no arranca o falla health check:** `rep-updater apply` revierte automáticamente `/opt/rep/current` al release anterior, restaura el backup SQLite si hubo cambio de esquema sin tráfico servido, reinicia el servicio y retira `/run/rep/maintenance.json` solo tras confirmar salud.
2. **Corte de energía o `SIGKILL` durante `apply`/`rollback`:**
   - Si el equipo se reinició, `/run/rep/maintenance.json` (en `tmpfs`) se limpia automáticamente y `systemd` arranca `/opt/rep/current` (siempre íntegro por intercambio atómico).
   - Si el servidor sigue bloqueado en modo mantenimiento (`503`), revisar `rep-updater status`, confirmar salud del backend y ejecutar `rep-updater maintenance-off`.
3. **Restauración manual de base de datos (desastre):**
   - Detener el servicio (`sudo systemctl stop rep-server-launcher.service`).
   - Verificar integridad del respaldo: `sqlite3 /var/backups/rep/<backup>.db "PRAGMA integrity_check;"`.
   - Reemplazar `/var/lib/rep/datos/rep.db` (eliminando `-wal`/`-shm` antiguos), asegurar `chown rep:rep` y `chmod 0600`, y arrancar el servicio.

## 4. Política de versionado y evolución (Fase 8)

- **Versionado semántico (`MAJOR.MINOR.PATCH`):** `main` es la única rama estable consumida por `rep-updater`.
- **Regla de migraciones (expand-contract):** Toda nueva migración SQLx en `REP/migrations/sqlite/` debe ser **aditiva** y compatible hacia atrás con el release inmediatamente anterior para garantizar rollback de software sin pérdida de datos.
- **Mantenimiento preventivo recomendado:**
  - Revisar semanalmente `rep-updater history`, logs en `/var/log/rep` y `/var/log/rep-updater`, y espacio libre en disco (> 3 GB).
  - Probar mensualmente la restauración de un respaldo en un archivo temporal (`PRAGMA integrity_check`).
  - Mantener `verify_signatures=true` en `/etc/rep/update.conf` una vez importada la clave GPG/SSH del mantenedor.

## 5. Checklist obligatoria en hardware objetivo (antes de puesta en producción)

- [ ] Instalación limpia en **Ubuntu 26.04.1 LTS** (sin `--staging-root`) verificando usuarios `rep` y `rep-updater`.
- [ ] Verificación real de `systemd-tmpfiles --create /usr/lib/tmpfiles.d/rep.conf`, `visudo -cf /etc/sudoers.d/rep-updater` y `systemd-analyze verify`.
- [ ] Prueba real de `rep-updater prepare` y `rep-updater apply` + `rollback` en **Intel Celeron N4500 (2 hilos / 8 GB RAM / NVMe)** midiendo tiempo y RAM pico.
- [ ] Prueba multi-equipo en LAN escolar (descubrimiento UDP + mDNS + `appRep` escritorio + Android + `rep-launcher-gui`).
- [ ] Configuración de clave SSH de solo lectura y `known_hosts` para `rep-updater` (o remoto HTTPS) y firma de commits (`verify_signatures=true`).
