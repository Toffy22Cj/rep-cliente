#!/usr/bin/env bash
set -euo pipefail

# Instalador / actualizador estándar de REP para Ubuntu Desktop y Ubuntu Server (headless).
#
# Modelo de releases inmutables y matriz de permisos (sin root permanente ni 777):
#   - /opt/rep                     -> root:rep-updater       (0775, intercambio atómico de symlink current)
#   - /opt/rep/current             -> rep-updater:rep-updater (symlink -> versions/<release-id>)
#   - /opt/rep/versions            -> rep-updater:rep        (0755, releases inmutables con manifest.json)
#   - /opt/rep/updater             -> root:root              (0755, binario rep-updater)
#   - /opt/rep/source, staging     -> rep-updater:rep-updater (0700)
#   - /etc/rep                     -> root:root              (0755)
#   - /etc/rep/launcher.conf       -> root:rep               (0640)
#   - /etc/rep/update.conf         -> root:root              (0644, sin secretos; legible por rep y rep-updater)
#   - /var/lib/rep{,/datos,/uploads}, /var/backups/rep, /var/log/rep -> rep:rep (0700)
#   - /run/rep                     -> rep:rep-updater        (0770, coordinación de mantenimiento)
#   - /var/lib/rep-updater, /var/log/rep-updater -> rep-updater:rep-updater (0700)
#
# Uso:
#   Ubuntu Server (headless, sin GUI):
#     sudo ./instalar-ubuntu.sh --mode server --launcher ./rep-launcher --server ./rep-server --static ./static [--updater ./rep-updater]
#   Ubuntu Desktop (o servidor con GUI):
#     sudo ./instalar-ubuntu.sh --mode desktop --launcher ./rep-launcher --client ./appRep --server ./rep-server --static ./static [--updater ./rep-updater]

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
      echo "Instale en Ubuntu los paquetes del cliente gráfico: sudo apt update && sudo apt install -y libqt6core6t64 libqt6network6t64 libqt6gui6t64 libqt6qml6 libqt6quick6 libqt6quickcontrols2-6 libqt6keychain1 libsqlite3-0" >&2
    else
      echo "Instale en Ubuntu (Server/Desktop) los paquetes base: sudo apt update && sudo apt install -y libqt6core6t64 libqt6network6t64 libsqlite3-0" >&2
    fi
    return 1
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
  if ! id -u rep-updater >/dev/null 2>&1; then
    useradd --system --home-dir /opt/rep/staging --shell /usr/sbin/nologin --comment "REP Update Builder" rep-updater
  fi

  # 2. Si es una actualización con servicio activo: respaldo SQLite online previo + parada limpia
  if command -v systemctl >/dev/null 2>&1 && systemctl is-active --quiet rep-server-launcher.service 2>/dev/null; then
    SERVICE_ACTIVE=1
    echo "[1/6] Servicio activo detectado: generando respaldo SQLite previo a actualización..."
    ACTIVE_LAUNCHER="/opt/rep/current/bin/rep-launcher"
    [[ ! -x "$ACTIVE_LAUNCHER" && -x /opt/rep/bin/rep-launcher ]] && ACTIVE_LAUNCHER="/opt/rep/bin/rep-launcher"
    if [[ -x "$ACTIVE_LAUNCHER" && -f /var/lib/rep/datos/rep.db ]]; then
      sudo -u rep "$ACTIVE_LAUNCHER" --mode server --config /etc/rep/launcher.conf backup
    fi
    echo "[2/6] Deteniendo rep-server-launcher.service ordenadamente (WAL checkpoint)..."
    systemctl stop rep-server-launcher.service
  fi
fi

# 3. Estructura de directorios FHS y releases con permisos estrictos
echo "[3/6] Creando estructura FHS y permisos en '${ROOT:-/}'..."
install -d -m 0775 "${ROOT}/opt/rep"
install -d -m 0755 \
  "${ROOT}/opt/rep/versions" \
  "${ROOT}/opt/rep/updater" \
  "${ROOT}/opt/rep/share/doc/rep" \
  "${ROOT}/etc/rep" \
  "${ROOT}/etc/systemd/system" \
  "${ROOT}/usr/lib/tmpfiles.d" \
  "${ROOT}/usr/local/bin"

if [[ -n "$CLIENT_BIN" ]]; then
  install -d -m 0755 "${ROOT}/opt/rep/share/icons" "${ROOT}/usr/share/applications"
fi

if [[ "$IS_STAGED" == "0" ]]; then
  chown root:rep-updater /opt/rep
  chmod 0775 /opt/rep
  chown rep-updater:rep /opt/rep/versions
  chmod 0755 /opt/rep/versions
  chown root:root /opt/rep/updater /opt/rep/share /opt/rep/share/doc /opt/rep/share/doc/rep /etc/rep
  chmod 0755 /opt/rep/updater /etc/rep
  install -d -m 0700 -o rep-updater -g rep-updater /opt/rep/staging /opt/rep/source /var/lib/rep-updater /var/log/rep-updater
  install -d -m 0700 -o rep -g rep /var/lib/rep /var/lib/rep/datos /var/lib/rep/uploads /var/backups/rep /var/log/rep
  install -d -m 0770 -o rep -g rep-updater /run/rep
else
  install -d -m 0700 "${ROOT}/opt/rep/staging" "${ROOT}/opt/rep/source" "${ROOT}/var/lib/rep-updater" "${ROOT}/var/log/rep-updater"
  install -d -m 0700 "${ROOT}/var/lib/rep" "${ROOT}/var/lib/rep/datos" "${ROOT}/var/lib/rep/uploads" "${ROOT}/var/backups/rep" "${ROOT}/var/log/rep"
  install -d -m 0770 "${ROOT}/run/rep"
fi

# 4. Crear release inmutable en /opt/rep/versions/<release-id> y activar /opt/rep/current atómicamente
PREV_RELEASE_ID=""
if [[ -L "${ROOT}/opt/rep/current" ]]; then
  PREV_TARGET="$(readlink "${ROOT}/opt/rep/current" || true)"
  PREV_RELEASE_ID="$(basename "$PREV_TARGET")"
fi

if [[ ! -d "${ROOT}/opt/rep/versions/release-initial" ]]; then
  RELEASE_ID="release-initial"
else
  RELEASE_ID="release-install-$(date -u +%Y%m%d-%H%M%S)"
fi

RELEASE_DIR="${ROOT}/opt/rep/versions/${RELEASE_ID}"
RELEASE_BIN_DIR="${RELEASE_DIR}/bin"
RELEASE_STATIC_DIR="${RELEASE_DIR}/share/rep-server/static"

echo "[4/6] Creando release inmutable ${RELEASE_ID} y activando ${ROOT}/opt/rep/current..."
install -d -m 0755 "$RELEASE_BIN_DIR" "${RELEASE_DIR}/share/rep-server"

BIN_PAIRS=("rep-launcher:${LAUNCHER_BIN}" "rep-server:${SERVER_BIN}")
if [[ -n "$CLIENT_BIN" ]]; then
  BIN_PAIRS+=("appRep:${CLIENT_BIN}")
fi

ARTIFACTS_JSON=""
for pair in "${BIN_PAIRS[@]}"; do
  name="${pair%%:*}"
  src="${pair#*:}"
  dst="${RELEASE_BIN_DIR}/${name}"
  install -m 0755 "$src" "$dst"
  sha="$(sha256sum "$dst" | awk '{print $1}')"
  if [[ -n "$ARTIFACTS_JSON" ]]; then
    ARTIFACTS_JSON="${ARTIFACTS_JSON},\n"
  fi
  ARTIFACTS_JSON="${ARTIFACTS_JSON}    \"${name}\": \"${sha}\""
done

cp -a "$STATIC_DIR" "$RELEASE_STATIC_DIR"
chmod -R a+rX,go-w "$RELEASE_STATIC_DIR"

CREATED_UTC="$(date -u +%Y-%m-%dT%H:%M:%S.000Z)"
cat > "${RELEASE_DIR}/manifest.json" <<EOF
{
  "releaseId": "${RELEASE_ID}",
  "transactionId": "installer-${RELEASE_ID}",
  "createdAtUtc": "${CREATED_UTC}",
  "previousReleaseId": "${PREV_RELEASE_ID}",
  "hasStatic": true,
  "commits": {},
  "artifacts": {
$(printf "%b" "$ARTIFACTS_JSON")
  }
}
EOF
chmod 0644 "${RELEASE_DIR}/manifest.json"

if [[ "$IS_STAGED" == "0" ]]; then
  chown -R rep-updater:rep "$RELEASE_DIR"
fi

# Activación atómica del enlace simbólico /opt/rep/current -> versions/<RELEASE_ID>
TMP_LINK="${ROOT}/opt/rep/.current.tmp.$$"
rm -f "$TMP_LINK"
ln -s "versions/${RELEASE_ID}" "$TMP_LINK"
if [[ "$IS_STAGED" == "0" ]]; then
  chown -h rep-updater:rep-updater "$TMP_LINK"
fi
mv -Tf "$TMP_LINK" "${ROOT}/opt/rep/current"

# Documentación e ícono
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

# 5. Configuración inicial (apuntando exclusivamente a /opt/rep/current), systemd y tmpfiles.d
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
    echo "backend_bin=/opt/rep/current/bin/rep-server"
    if [[ -n "$CLIENT_BIN" ]]; then
      echo "client_bin=/opt/rep/current/bin/appRep"
    fi
    echo "static_dir=/opt/rep/current/share/rep-server/static"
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
  UPDATER_DST="${ROOT}/opt/rep/updater/rep-updater"
  if [[ -f "$UPDATER_DST" ]]; then
    cp -f "$UPDATER_DST" "${UPDATER_DST}.prev"
  fi
  install -m 0755 "$UPDATER_BIN" "${UPDATER_DST}.new"
  mv -f "${UPDATER_DST}.new" "$UPDATER_DST"
  [[ "$IS_STAGED" == "0" ]] && chown root:root "$UPDATER_DST"
  ln -sf /opt/rep/updater/rep-updater "${ROOT}/usr/local/bin/rep-updater"

  install -m 0644 "$SCRIPT_DIR/rep-updater.service" "${ROOT}/etc/systemd/system/rep-updater.service"
  install -m 0644 "$SCRIPT_DIR/rep-updater.timer" "${ROOT}/etc/systemd/system/rep-updater.timer"
  if [[ -f "$SCRIPT_DIR/../../docs/UPDATE_SYSTEM.md" ]]; then
    install -m 0644 "$SCRIPT_DIR/../../docs/UPDATE_SYSTEM.md" "${ROOT}/opt/rep/share/doc/rep/UPDATE_SYSTEM.md"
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
state_dir=/var/lib/rep-updater
log_dir=/var/log/rep-updater

[logging]
enabled=true
max_size_mb=10
retention=5
EOF
    chmod 0644 "${ROOT}/etc/rep/update.conf"
    [[ "$IS_STAGED" == "0" ]] && chown root:root "${ROOT}/etc/rep/update.conf"
  fi
fi

install -m 0644 "$SCRIPT_DIR/rep-server-launcher.service" "${ROOT}/etc/systemd/system/rep-server-launcher.service"
install -m 0644 "$SCRIPT_DIR/rep-tmpfiles.conf" "${ROOT}/usr/lib/tmpfiles.d/rep.conf"
if [[ -n "$CLIENT_BIN" ]]; then
  install -m 0644 "$SCRIPT_DIR/rep.desktop" "${ROOT}/usr/share/applications/rep.desktop"
fi
ln -sf /opt/rep/current/bin/rep-launcher "${ROOT}/usr/local/bin/rep-launcher"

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
  echo "Instalación aislada (staging) completada en: ${ROOT} (release=${RELEASE_ID})"
fi
