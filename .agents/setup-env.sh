#!/usr/bin/env bash
set -euo pipefail

IDF_VERSION="v5.4.4"
IDF_DIR="${HOME}/esp/esp-idf"
ENV_FILE="${HOME}/.esp-idf-env.sh"
BASHRC="${HOME}/.bashrc"

REQUIRED_PKGS=(
  flex
  bison
  gperf
  dfu-util
  libusb-1.0-0
  git
  wget
  python3
  python3-pip
  python3-venv
  cmake
  ninja-build
  ccache
  libffi-dev
  libssl-dev
)

missing_pkgs=()
for pkg in "${REQUIRED_PKGS[@]}"; do
  if ! dpkg -s "${pkg}" >/dev/null 2>&1; then
    missing_pkgs+=("${pkg}")
  fi
done

if [ "${#missing_pkgs[@]}" -gt 0 ]; then
  sudo apt-get update
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "${missing_pkgs[@]}"
fi

# Install KiCad 10 (kicad-cli) for headless ERC/DRC and Gerber/BOM/render exports
if ! command -v kicad-cli >/dev/null 2>&1 || ! kicad-cli --version 2>/dev/null | grep -q '^10\.'; then
  if ! grep -rq "kicad/kicad-10.0-releases" /etc/apt/sources.list /etc/apt/sources.list.d/ 2>/dev/null; then
    if ! command -v add-apt-repository >/dev/null 2>&1; then
      sudo apt-get update
      sudo DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends software-properties-common
    fi
    sudo DEBIAN_FRONTEND=noninteractive add-apt-repository -y ppa:kicad/kicad-10.0-releases
  fi
  sudo apt-get update
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends kicad
fi

mkdir -p "$(dirname "${IDF_DIR}")"
if [ ! -d "${IDF_DIR}/.git" ]; then
  git clone --branch "${IDF_VERSION}" --depth 1 --recursive --shallow-submodules \
    https://github.com/espressif/esp-idf.git "${IDF_DIR}"
fi

"${IDF_DIR}/install.sh" esp32s3

# Strip any non-interactive early-return guard so non-interactive shells load exports via BASH_ENV
touch "${BASHRC}"
sed -i '/case \$- in/,/esac/d' "${BASHRC}" 2>/dev/null || true

# Unset pre-existing IDF vars so idf_tools.py always emits a complete, deterministic export line
EXPORT_LINE="$(
  env -u IDF_PYTHON_ENV_PATH -u ESP_IDF_VERSION -u OPENOCD_SCRIPTS -u ESP_ROM_ELF_DIR -u IDF_DEACTIVATE_FILE_PATH \
    IDF_PATH="${IDF_DIR}" python3 "${IDF_DIR}/tools/idf_tools.py" export --format=shell \
    | sed 's/;export IDF_DEACTIVATE_FILE_PATH="[^"]*"//'
)"

{
  printf 'export IDF_PATH=%q\n' "${IDF_DIR}"
  cat <<'EOF'
export IDF_TOOLS_EXPORT_CMD="$IDF_PATH/export.sh"
export IDF_TOOLS_INSTALL_CMD="$IDF_PATH/install.sh"
export IDF_CCACHE_ENABLE=1
case ":$PATH:" in
  *":$IDF_PATH/tools:"*) ;;
  *)
EOF
  printf '    %s\n' "${EXPORT_LINE}"
  cat <<'EOF'
    export PATH="$IDF_PATH/components/espcoredump:$IDF_PATH/components/partition_table:$IDF_PATH/components/app_update:$PATH"
    ;;
esac
EOF
} > "${ENV_FILE}"

SOURCE_LINE='[ -f "$HOME/.esp-idf-env.sh" ] && . "$HOME/.esp-idf-env.sh"'
grep -qxF "${SOURCE_LINE}" "${BASHRC}" || echo "${SOURCE_LINE}" >> "${BASHRC}"

# Smoke-check the installed tools
# shellcheck disable=SC1090
. "${ENV_FILE}"
idf.py --version
kicad-cli --version
