#!/usr/bin/env bash
# Builds the Vion bridge for iOS/iPadOS devices and the simulator, then lays out a folder that can
# be dragged into another Xcode project:
#
#   <output>/VionBridge/
#     VionBridge.xcframework      static library (device arm64 + simulator arm64) with headers
#     Frameworks/                 MoltenVK.xcframework (static) and the FFmpeg xcframeworks (dynamic)
#     Resources/                  shaders-builtin.zip and OpenSans-Regular.ttf for the app bundle
#     include/VionBridge/         ios_bridge.h and module.modulemap
#     VionBridge.xcconfig         build settings and linker flags for the app target
#     VionBridge.entitlements     the memory entitlements the emulator relies on
#     README.md
#
# Usage: vita3k/any-apple-os/build-xcframework.sh [output-dir]
# Environment: CONFIG (default Release), GENERATOR (default Ninja, or "Xcode"), BUILD_ROOT
# (default build/any-apple-os in the repository), JOBS (default: all cores).

set -euo pipefail

if [[ "$(uname -s)" != "Darwin" ]]; then
	echo "build-xcframework.sh needs macOS with Xcode installed." >&2
	exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
CONFIG="${CONFIG:-Release}"
GENERATOR="${GENERATOR:-Ninja}"
BUILD_ROOT="${BUILD_ROOT:-${REPO_ROOT}/build/any-apple-os}"
OUTPUT_DIR="${1:-${REPO_ROOT}/dist/any-apple-os}"
JOBS="${JOBS:-$(sysctl -n hw.ncpu)}"
DEPLOYMENT_TARGET="17.0"

SDKS=(iphoneos iphonesimulator)

for sdk in "${SDKS[@]}"; do
	build_dir="${BUILD_ROOT}/${sdk}"
	echo "==> Configuring for ${sdk} (${CONFIG}, ${GENERATOR})"

	cmake_args=(
		-S "${REPO_ROOT}"
		-B "${build_dir}"
		-G "${GENERATOR}"
		-DCMAKE_SYSTEM_NAME=iOS
		-DCMAKE_OSX_SYSROOT="${sdk}"
		-DCMAKE_OSX_ARCHITECTURES=arm64
		-DCMAKE_OSX_DEPLOYMENT_TARGET="${DEPLOYMENT_TARGET}"
		-DVITA3K_STATIC_MOLTENVK=ON
	)
	if [[ "${GENERATOR}" != "Xcode" ]]; then
		cmake_args+=(-DCMAKE_BUILD_TYPE="${CONFIG}")
	fi
	cmake "${cmake_args[@]}"

	echo "==> Building VionBridgePackage for ${sdk}"
	cmake --build "${build_dir}" --config "${CONFIG}" --target VionBridgePackage --parallel "${JOBS}"
done

device_package="${BUILD_ROOT}/iphoneos/VionBridge/iphoneos/package"
simulator_package="${BUILD_ROOT}/iphonesimulator/VionBridge/iphonesimulator/package"
dest="${OUTPUT_DIR}/VionBridge"

echo "==> Creating VionBridge.xcframework"
rm -rf "${dest}"
mkdir -p "${dest}"

xcodebuild -create-xcframework \
	-library "${device_package}/lib/libVionBridge.a" -headers "${device_package}/include" \
	-library "${simulator_package}/lib/libVionBridge.a" -headers "${simulator_package}/include" \
	-output "${dest}/VionBridge.xcframework"

# MoltenVK and FFmpeg come as xcframeworks that already hold device and simulator slices.
cp -R "${device_package}/Frameworks" "${dest}/Frameworks"
cp -R "${device_package}/Resources" "${dest}/Resources"
cp -R "${device_package}/include" "${dest}/include"
cp "${device_package}/VionBridge.xcconfig" "${dest}/VionBridge.xcconfig"
cp "${device_package}/README.md" "${dest}/README.md"
cp "${device_package}/VionBridge.entitlements" "${dest}/VionBridge.entitlements"

echo "==> Done: ${dest}"
