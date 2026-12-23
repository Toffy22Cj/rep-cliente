#!/usr/bin/env bash
set -euo pipefail

# Instalador / actualizador estándar de REP para Ubuntu Desktop y Ubuntu Server (headless).
#
# Propiedad y permisos aplicados:
#   - /opt/rep               -> root:root (0755 binarios/directorios, 0644 docs/iconos)
#   - /etc/rep               -> root:rep  (0750 dir, 0640 launcher.conf; servicio solo lectura)
#   - /var/lib/rep           -> rep:rep   (0700)
#   - /var/log/rep           -> rep:rep   (0700)
#   - /var/backups/rep       -> rep:rep   (0700)
#   - /run/rep               -> rep:rep   (0700)
#
# Uso:
#   Ubuntu Server (headless, sin GUI):
#     sudo ./instalar-ubuntu.sh --mode server --launcher ./rep-launcher --server ./rep-server --static ./static
#   Ubuntu Desktop (o servidor con GUI):
#     sudo ./instalar-ubuntu.sh --mode desktop --launcher ./rep-launcher --client ./appRep --server ./rep-server --static ./static

LAUNCHER_BIN=""
CLIENT_BIN=""
SERVER_BIN=""
UPDATER_BIN=""
STATIC_DIR=""
ICON_FILE=""
DOC_FILE=""
INSTALL_MODE="desktop"
STAGING_ROOT=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    --launcher)     LAUNCHER_BIN="$2"; shift 2 ;;
    --client)       CLIENT_BIN="$2"; shift 2 ;;
    --server)       SERVER_BIN="$2"; shift 2 ;;
    --updater)      UPDATER_BIN="$2"; shift 2 ;;
    --static)       STATIC_DIR="$2"; shift 2 ;;
    --icon)         ICON_FILE="$2"; shift 2 ;;
    --doc)          DOC_FILE="$2"; shift 2 ;;
    --mode)         INSTALL_MODE="$2"; shift 2 ;;
    --staging-root) STAGING_ROOT="$2"; shift 2 ;;
    -h|--help)
      echo "Uso: sudo $0 --launcher <bin> --server <bin> --static <dir> [--client <bin>] [--updater <bin>] [--doc <md>] [--icon <png>] [--mode desktop|server] [--staging-root <dir>]"
      exit 0
      ;;
    *) echo "Opción desconocida: $1" >&2; exit 2 ;;
  esac
done

if [[ "$INSTALL_MODE" != "desktop" && "$INSTALL_MODE" != "server" ]]; then
  echo "Error: --mode debe ser 'desktop' o 'server' (recibido: '${INSTALL_MODE}')." >&2
  exit 2
fi

if [[ -z "$STAGING_ROOT" && $EUID -ne 0 ]]; then
  echo "Error: ejecute este instalador con sudo/root (o use --staging-root para pruebas aisladas)." >&2
  exit 1
fi

# En modo desktop --client es obligatorio; en modo server (headless) es opcional (M-1)
if [[ "$INSTALL_MODE" == "desktop" && -z "$CLIENT_BIN" ]]; then
  echo "Error: --client <ruta/appRep> es obligatorio en --mode desktop." >&2
  exit 1
fi

for f in "$LAUNCHER_BIN" "$SERVER_BIN"; do
  if [[ -z "$f" || ! -x "$f" ]]; then
    echo "Error: binario faltante o no ejecutable: '${f}'" >&2
    exit 1
  fi
done
if [[ -n "$CLIENT_BIN" && ! -x "$CLIENT_BIN" ]]; then
  echo "Error: binario --client no encontrado o no ejecutable: '${CLIENT_BIN}'" >&2
  exit 1
fi
if [[ -n "$UPDATER_BIN" && ! -x "$UPDATER_BIN" ]]; then
  echo "Error: binario --updater no encontrado o no ejecutable: '${UPDATER_BIN}'" >&2
  exit 1
fi
if [[ -z "$STATIC_DIR" || ! -f "$STATIC_DIR/admin/index.html" ]]; then
  echo "Error: directorio static inválido (debe contener admin/index.html): '${STATIC_DIR}'" >&2
  exit 1
fi

# Comprobación previa de dependencias dinámicas (Qt6 Core, Qt6 Network, SQLite3; GUI solo si --client)
check_binary_deps() {
  local bin="$1"
  local label="$2"
  local is_gui="$3"
  if ! command -v ldd >/dev/null 2>&1; then
    echo "Aviso: 'ldd' no está disponible; omitiendo verificación automática de librerías para ${label}." >&2
    return 0
  fi
  local ldd_out
  ldd_out="$(ldd "$bin" 2>&1 || true)"
  local missing
  missing="$(echo "$ldd_out" | grep -F "not found" || true)"
  if [[ -n "$missing" ]]; then
    echo "Error: faltan librerías dinámicas requeridas por ${label} (${bin}):" >&2
    echo "$missing" >&2
    if [[ "$is_gui" == "1" ]]; then
      echo "Instale en Ubuntu los paquetes del cliente gráfico: sudo apt update && sudo apt install -y libqt6core6 libqt6network6 libqt6gui6 libqt6qml6 libqt6quick6 libqt6quickcontrols2-6 libqt6keychain1 libsqlite3-0" >&2
    else
      echo "Instale en Ubuntu (Server/Desktop) los paquetes base: sudo apt update && sudo apt install -y libqt6core6 libqt6network6 libsqlite3-0 (en Ubuntu 24.04+: libqt6core6t64 libqt6network6t64 libsqlite3-0)" >&2
    fi
    return 1
  fi
  if [[ "$label" == "rep-launcher" ]]; then
    for lib in "libQt6Core.so" "libQt6Network.so" "libsqlite3.so"; do
      if ! echo "$ldd_out" | grep -qF "$lib"; then
        echo "Aviso: ${label} no reportó enlace dinámico con ${lib} (puede estar enlazado estáticamente)." >&2
      fi
    done
  fi
  return 0
}

check_binary_deps "$LAUNCHER_BIN" "rep-launcher" 0
if [[ -n "$CLIENT_BIN" ]]; then
  check_binary_deps "$CLIENT_BIN" "appRep" 1
fi
if [[ -n "$UPDATER_BIN" ]]; then
  check_binary_deps "$UPDATER_BIN" "rep-updater" 0
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="${STAGING_ROOT%/}"
IS_STAGED=0
[[ -n "$ROOT" ]] && IS_STAGED=1
SERVICE_ACTIVE=0

# Resolver documentación docs/LAUNCHER.md (M-2)
if [[ -z "$DOC_FILE" ]]; then
  for cand in \
    "$SCRIPT_DIR/../../docs/LAUNCHER.md" \
    "$SCRIPT_DIR/../docs/LAUNCHER.md" \
    "$SCRIPT_DIR/LAUNCHER.md"; do
    if [[ -f "$cand" ]]; then
      DOC_FILE="$cand"
      break
    fi
  done
fi

# 1. Usuarios de sistema dedicados sin shell ni privilegios innecesarios (solo en instalación real)
if [[ "$IS_STAGED" == "0" ]]; then
  if ! id -u rep >/dev/null 2>&1; then
    useradd --system --home-dir /var/lib/rep --shell /usr/sbin/nologin --comment "REP Backend Service" rep
  fi
  if [[ -n "$UPDATER_BIN" ]] && ! id -u rep-updater >/dev/null 2>&1; then
    useradd --system --home-dir /opt/rep/staging --shell /usr/sbin/nologin --comment "REP Update Builder" rep-updater
  fi

  # 2. Si es una actualización con servicio activo: respaldo SQLite online previo + parada limpia
  if command -v systemctl >/dev/null 2>&1 && systemctl is-active --quiet rep-server-launcher.service 2>/dev/null; then
    SERVICE_ACTIVE=1
    echo "[1/6] Servicio activo detectado: generando respaldo SQLite previo a actualización..."
    if [[ -x /opt/rep/bin/rep-launcher && -f /var/lib/rep/datos/rep.db ]]; then
      sudo -u rep /opt/rep/bin/rep-launcher --mode server --config /etc/rep/launcher.conf backup
    fi
    echo "[2/6] Deteniendo rep-server-launcher.service ordenadamente (WAL checkpoint)..."
    systemctl stop rep-server-launcher.service
  fi
fi

# 3. Estructura de directorios FHS con permisos y propietarios estrictos
echo "[3/6] Creando estructura FHS y permisos en '${ROOT:-/}'..."
install -d -m 0755 \
  "${ROOT}/opt/rep/bin" \
  "${ROOT}/opt/rep/share/rep-server" \
  "${ROOT}/opt/rep/share/doc/rep" \
  "${ROOT}/etc/systemd/system" \
  "${ROOT}/usr/lib/tmpfiles.d" \
  "${ROOT}/usr/local/bin"

if [[ -n "$CLIENT_BIN" ]]; then
  install -d -m 0755 "${ROOT}/opt/rep/share/icons" "${ROOT}/usr/share/applications"
fi

if [[ "$IS_STAGED" == "0" ]]; then
  # /opt/rep: root:root | /etc/rep: root:rep (0750, solo lectura para servicio)
  chown -R root:root /opt/rep
  install -d -m 0750 -o root -g rep /etc/rep
  # Datos, backups, logs y runtime: rep:rep (0700)
  install -d -m 0700 -o rep -g rep /var/lib/rep /var/lib/rep/datos /var/lib/rep/uploads /var/backups/rep /var/log/rep /run/rep
else
  install -d -m 0750 "${ROOT}/etc/rep"
  install -d -m 0700 "${ROOT}/var/lib/rep" "${ROOT}/var/lib/rep/datos" "${ROOT}/var/lib/rep/uploads" "${ROOT}/var/backups/rep" "${ROOT}/var/log/rep" "${ROOT}/run/rep"
fi

# 4. Instalación atómica de binarios, recursos estáticos y documentación (conservando .prev para rollback)
echo "[4/6] Instalando binarios en ${ROOT}/opt/rep/bin y estáticos en ${ROOT}/opt/rep/share/rep-server/static..."
BIN_PAIRS=("rep-launcher:${LAUNCHER_BIN}" "rep-server:${SERVER_BIN}")
if [[ -n "$CLIENT_BIN" ]]; then
  BIN_PAIRS+=("appRep:${CLIENT_BIN}")
fi

for pair in "${BIN_PAIRS[@]}"; do
  name="${pair%%:*}"
  src="${pair#*:}"
  dst="${ROOT}/opt/rep/bin/${name}"
  if [[ -f "$dst" ]]; then
    cp -f "$dst" "${dst}.prev"
  fi
  install -m 0755 "$src" "${dst}.new"
  mv -f "${dst}.new" "$dst"
  [[ "$IS_STAGED" == "0" ]] && chown root:root "$dst"
done

rm -rf "${ROOT}/opt/rep/share/rep-server/static.new"
cp -a "$STATIC_DIR" "${ROOT}/opt/rep/share/rep-server/static.new"
rm -rf "${ROOT}/opt/rep/share/rep-server/static.prev"
if [[ -d "${ROOT}/opt/rep/share/rep-server/static" ]]; then
  mv "${ROOT}/opt/rep/share/rep-server/static" "${ROOT}/opt/rep/share/rep-server/static.prev"
fi
mv "${ROOT}/opt/rep/share/rep-server/static.new" "${ROOT}/opt/rep/share/rep-server/static"
chmod -R a+rX,go-w "${ROOT}/opt/rep/share/rep-server/static"
[[ "$IS_STAGED" == "0" ]] && chown -R root:root "${ROOT}/opt/rep/share/rep-server/static"

# Documentación LAUNCHER.md referenciada por rep-server-launcher.service (M-2)
if [[ -n "$DOC_FILE" && -f "$DOC_FILE" ]]; then
  install -m 0644 "$DOC_FILE" "${ROOT}/opt/rep/share/doc/rep/LAUNCHER.md"
  [[ "$IS_STAGED" == "0" ]] && chown root:root "${ROOT}/opt/rep/share/doc/rep/LAUNCHER.md"
else
  echo "Aviso: no se encontró docs/LAUNCHER.md; /opt/rep/share/doc/rep/LAUNCHER.md no fue instalado." >&2
fi

if [[ -n "$CLIENT_BIN" ]]; then
  if [[ -n "$ICON_FILE" && -f "$ICON_FILE" ]]; then
    install -m 0644 "$ICON_FILE" "${ROOT}/opt/rep/share/icons/rep-cliente.png"
  elif [[ -f "$SCRIPT_DIR/../recursos/rep-cliente.png" ]]; then
    install -m 0644 "$SCRIPT_DIR/../recursos/rep-cliente.png" "${ROOT}/opt/rep/share/icons/rep-cliente.png"
  fi
fi

# 5. Configuración inicial (root:rep 0640), unidad systemd, tmpfiles.d y .desktop solo si hay cliente
echo "[5/6] Configurando ${ROOT}/etc/rep/launcher.conf, unidad systemd y tmpfiles.d..."
if [[ ! -f "${ROOT}/etc/rep/launcher.conf" ]]; then
  {
    echo "# Configuración institucional de rep-launcher (sin contraseñas ni tokens)"
    echo "[server]"
    echo "bind_host=0.0.0.0"
    echo "port=8080"
    echo "discovery=true"
    echo "mdns=true"
    echo "hotspot=true"
    echo "backend_bin=/opt/rep/bin/rep-server"
    if [[ -n "$CLIENT_BIN" ]]; then
      echo "client_bin=/opt/rep/bin/appRep"
    fi
    echo "static_dir=/opt/rep/share/rep-server/static"
    echo "data_dir=/var/lib/rep"
    echo "backup_dir=/var/backups/rep"
    echo "log_dir=/var/log/rep"
    echo "runtime_dir=/run/rep"
    echo "backup_retention=14"
  } > "${ROOT}/etc/rep/launcher.conf"
  chmod 0640 "${ROOT}/etc/rep/launcher.conf"
  [[ "$IS_STAGED" == "0" ]] && chown root:rep "${ROOT}/etc/rep/launcher.conf"
fi

if [[ -n "$UPDATER_BIN" ]]; then
  install -d -m 0755 "${ROOT}/opt/rep/updater" "${ROOT}/opt/rep/versions" "${ROOT}/opt/rep/source" "${ROOT}/opt/rep/staging"
  install -m 0755 "$UPDATER_BIN" "${ROOT}/opt/rep/updater/rep-updater"
  ln -sf /opt/rep/updater/rep-updater "${ROOT}/usr/local/bin/rep-updater"
  install -m 0644 "$SCRIPT_DIR/rep-updater.service" "${ROOT}/etc/systemd/system/rep-updater.service"
  install -m 0644 "$SCRIPT_DIR/rep-updater.timer" "${ROOT}/etc/systemd/system/rep-updater.timer"
  if [[ -f "$SCRIPT_DIR/../../docs/UPDATE_SYSTEM.md" ]]; then
    install -m 0644 "$SCRIPT_DIR/../../docs/UPDATE_SYSTEM.md" "${ROOT}/opt/rep/share/doc/rep/UPDATE_SYSTEM.md"
  fi
  if [[ "$IS_STAGED" == "0" ]]; then
    install -d -m 0700 -o rep-updater -g rep-updater /var/lib/rep/update-state /var/log/rep/updater /opt/rep/staging /opt/rep/source
    chown root:root /opt/rep/updater/rep-updater
  else
    install -d -m 0700 "${ROOT}/var/lib/rep/update-state" "${ROOT}/var/log/rep/updater"
  fi
  if [[ ! -f "${ROOT}/etc/rep/update.conf" ]]; then
    cat > "${ROOT}/etc/rep/update.conf" <<'EOF'
# Configuración de REP Update System (sin credenciales ni secretos)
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

[release]
keep_previous_versions=2
rollback_enabled=true
health_check_timeout=60

[backup]
required_before_migration=true
verify_integrity=true

[paths]
versions_dir=/opt/rep/versions
staging_dir=/opt/rep/staging
state_dir=/var/lib/rep/update-state
log_dir=/var/log/rep/updater

[logging]
enabled=true
max_size_mb=10
retention=5
EOF
    chmod 0640 "${ROOT}/etc/rep/update.conf"
    [[ "$IS_STAGED" == "0" ]] && chown root:rep-updater "${ROOT}/etc/rep/update.conf"
  fi
fi

install -m 0644 "$SCRIPT_DIR/rep-server-launcher.service" "${ROOT}/etc/systemd/system/rep-server-launcher.service"
install -m 0644 "$SCRIPT_DIR/rep-tmpfiles.conf" "${ROOT}/usr/lib/tmpfiles.d/rep.conf"
if [[ -n "$CLIENT_BIN" ]]; then
  install -m 0644 "$SCRIPT_DIR/rep.desktop" "${ROOT}/usr/share/applications/rep.desktop"
fi
ln -sf /opt/rep/bin/rep-launcher "${ROOT}/usr/local/bin/rep-launcher"

# 6. Activación según modo solicitado
echo "[6/6] Finalizando instalación (modo=${INSTALL_MODE}, staging=${IS_STAGED})..."
if [[ "$IS_STAGED" == "0" ]]; then
  if command -v systemd-tmpfiles >/dev/null 2>&1; then
    systemd-tmpfiles --create /usr/lib/tmpfiles.d/rep.conf || true
  fi
  if command -v systemctl >/dev/null 2>&1; then
    systemctl daemon-reload
    if [[ "$INSTALL_MODE" == "server" || "$SERVICE_ACTIVE" == "1" ]]; then
      systemctl enable --now rep-server-launcher.service
      systemctl --no-pager status rep-server-launcher.service || true
    else
      echo "Instalación de escritorio completada. Inicie con 'rep-launcher' o desde el menú de aplicaciones."
    fi
  else
    echo "Aviso: 'systemctl' no está disponible; servicio instalado pero no habilitado automáticamente." >&2
  fi
else
  echo "Instalación aislada (staging) completada en: ${ROOT}"
fi
