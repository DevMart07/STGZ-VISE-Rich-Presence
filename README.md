# STGZ VISE Rich Presence

Version 0.4.1 · Windows x64 · Mart / STGZ

Activity now uses one line, for example Driving as Lucia in Vice City at 180 km/h. A tuned radio station appears on that same line. Existing custom station mappings remain compatible.

This VISE plugin sends game activity to the local Discord desktop client using its IPC pipe. It may show your character, location, mission, driving speed, radio station and elapsed play time. It includes a community link. Discord controls who can see your activity.

## Installation

Use StG Engine Recommended setup or place the contents of the release archive's plugins folder in the VISE plugins folder. Keep just one Vise_RPC_V2.asi. The station list is optional. Preserve your existing Vise_RPC_V2_RadioStations.txt when updating. Set GTA6_RPC_APP_ID in the game environment to the decimal application ID of your Discord application and restart the launcher. No application ID or credentials are bundled. Do not enter a Discord token. Without an ID the plugin cannot publish activity. Run the Discord desktop app before playing.

The optional local Vise_RPC_V2.diagnostic.log contains activity details. Set VISE_RPC_V2_DIAGNOSTICS=0 before launch to suppress it. Keep logs private. To stop sharing, disable the plugin in Mods with the game closed.

## Build and verification

Use MSVC x64, Windows SDK, CMake 3.25+ and the VISE 0.1.0 SDK with the vise::sdk_cpp target. The qualified StG runtime uses VISE 1.2.1. From the project root in PowerShell:

    cmake -S . -B build -G "Visual Studio 18 2026" -A x64 "-DVISE_SDK=$env:VISE_SDK" -DVISE_RPC_V2_BUILD_TESTS=ON
    cmake --build build --config Release
    ctest --test-dir build -C Release --output-on-failure

The output is build/Release/Vise_RPC_V2.asi. The offline tests exercise formatting, radio selection and local test pipe frames. The SDK host can check initialization and shutdown without the game. It cannot verify in-game activity or Discord visibility. Release checksums identify the distributed build. Locally linked binaries may differ.

## License

GPL-3.0-or-later. See LICENSE and licenses/VISE.txt for the VISE SDK notice. No game files or Discord credentials are included.