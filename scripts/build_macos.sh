#!/usr/bin/env bash
set -euo pipefail

# Build & install NeuralNote-Logic (AU/ARA2, VST3/ARA2, Standalone, and Logic Bridge app)
# on macOS Apple Silicon (Metal GPU enabled by default).

ARCH="$(uname -m)"
DO_INSTALL=1
BUILD_DIR="build-macos"
RUN_AUVAL=1

while [[ $# -gt 0 ]]; do
  case "$1" in
    --arch)
      ARCH="$2"
      shift 2
      ;;
    --build-dir)
      BUILD_DIR="$2"
      shift 2
      ;;
    --install)
      DO_INSTALL=1
      shift
      ;;
    --no-install)
      DO_INSTALL=0
      shift
      ;;
    --no-auval)
      RUN_AUVAL=0
      shift
      ;;
    -h|--help)
      cat <<'EOF'
Usage: ./scripts/build_macos.sh [options]

Options:
  --arch arm64|x86_64   Target architecture (default: host uname -m)
  --build-dir DIR       CMake build directory (default: build-macos)
  --install             Copy built bundles into ~/Library/Audio/Plug-Ins and ~/Applications (default)
  --no-install          Build only without installing
  --no-auval            Skip auval validation after installing
EOF
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 1
      ;;
  esac
done

if [[ "$(uname -s)" != "Darwin" ]]; then
  echo "Error: scripts/build_macos.sh must be run on macOS." >&2
  exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "${REPO_ROOT}"

for tool in cmake python3 git; do
  if ! command -v "${tool}" >/dev/null 2>&1; then
    echo "Error: '${tool}' is required. Install Xcode Command Line Tools / Homebrew tools first." >&2
    exit 1
  fi
done

# Ensure submodules (including ThirdParty/ARA_SDK nested repos) are present.
if [[ ! -f "ThirdParty/ARA_SDK/ARA_API/ARAInterface.h" ]]; then
  echo "Initializing git submodules..."
  git submodule update --init --recursive
fi

METAL_OPTS=()
if [[ "${ARCH}" == "x86_64" ]]; then
  echo "Building for x86_64 (CPU-only: ggml Metal is disabled on Intel Macs)."
  METAL_OPTS+=(-DGGS_METAL=OFF)
else
  if xcrun -sdk macosx metal --version >/dev/null 2>&1; then
    echo "Xcode Metal toolchain detected: precompiling Metal shaders (-DGGS_METAL_PRECOMPILED=ON)."
    METAL_OPTS+=(-DGGS_METAL=ON -DGGS_METAL_PRECOMPILED=ON)
  else
    echo "Warning: Xcode Metal toolchain not found."
    echo "  Tip: install it with 'xcodebuild -downloadComponent MetalToolchain' to skip first-launch shader compile."
    echo "  Continuing with runtime Metal shader compilation (-DGGS_METAL_PRECOMPILED=OFF)."
    METAL_OPTS+=(-DGGS_METAL=ON -DGGS_METAL_PRECOMPILED=OFF)
  fi
fi

GENERATOR_OPTS=()
if command -v ninja >/dev/null 2>&1; then
  GENERATOR_OPTS+=(-G Ninja)
fi

echo "Configuring CMake (${ARCH}, Release) in ${BUILD_DIR}..."
cmake -B "${BUILD_DIR}" ${GENERATOR_OPTS[@]+"${GENERATOR_OPTS[@]}"} \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES="${ARCH}" \
  -DNEURALNOTE_ENABLE_ARA=ON \
  ${METAL_OPTS[@]+"${METAL_OPTS[@]}"}

echo "Building AU, VST3, Standalone, and NeuralNote Logic Bridge..."
cmake --build "${BUILD_DIR}" --config Release --parallel \
  --target NeuralNote_AU NeuralNote_VST3 NeuralNote_Standalone NeuralNoteLogicBridge

ARTEFACTS="${BUILD_DIR}/NeuralNote_artefacts/Release"
AU_BUNDLE="${ARTEFACTS}/AU/NeuralNote.component"
VST3_BUNDLE="${ARTEFACTS}/VST3/NeuralNote.vst3"
APP_BUNDLE="${ARTEFACTS}/Standalone/NeuralNote.app"
BRIDGE_BUNDLE="${ARTEFACTS}/LogicBridge/NeuralNote Logic Bridge.app"

if [[ "${DO_INSTALL}" -eq 1 ]]; then
  AU_DEST="${HOME}/Library/Audio/Plug-Ins/Components"
  VST3_DEST="${HOME}/Library/Audio/Plug-Ins/VST3"
  APP_DEST="${HOME}/Applications"

  mkdir -p "${AU_DEST}" "${VST3_DEST}" "${APP_DEST}"

  echo "Installing bundles..."
  rm -rf "${AU_DEST}/NeuralNote.component" \
         "${VST3_DEST}/NeuralNote.vst3" \
         "${APP_DEST}/NeuralNote.app" \
         "${APP_DEST}/NeuralNote Logic Bridge.app"

  cp -R "${AU_BUNDLE}" "${AU_DEST}/"
  cp -R "${VST3_BUNDLE}" "${VST3_DEST}/"
  cp -R "${APP_BUNDLE}" "${APP_DEST}/"
  cp -R "${BRIDGE_BUNDLE}" "${APP_DEST}/"

  echo "Ad-hoc signing installed bundles for Apple Silicon..."
  codesign --force --deep --sign - "${AU_DEST}/NeuralNote.component"
  codesign --force --deep --sign - "${VST3_DEST}/NeuralNote.vst3"
  codesign --force --deep --sign - "${APP_DEST}/NeuralNote.app"
  codesign --force --deep --sign - "${APP_DEST}/NeuralNote Logic Bridge.app"

  echo "Refreshing Audio Unit registrar..."
  killall -9 AudioComponentRegistrar 2>/dev/null || true

  if [[ "${RUN_AUVAL}" -eq 1 ]]; then
    echo "Validating Audio Unit (aufx NRNT DrAu)..."
    auval -v aufx NRNT DrAu
  fi

  echo ""
  echo "Done! Next one-time step in Logic Pro:"
  echo "  Logic Pro -> Settings -> Audio -> File Editor -> External Sample Editor"
  echo "  Select: ${APP_DEST}/NeuralNote Logic Bridge.app"
else
  echo ""
  echo "Build finished (skipping install). Bundles located under ${ARTEFACTS}"
fi
