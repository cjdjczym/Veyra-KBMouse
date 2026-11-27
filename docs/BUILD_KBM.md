# Building Veyra KBMouse 2.2.1-kbm

This Windows x64 fork builds from the same application source baseline as [Veyra 2.2.1](https://github.com/Likely7/Veyra-NRVideo/releases/tag/v2.2.1). Use the upstream [build instructions](BUILD_2.2.1.md) for source pins, FFmpeg patches and vendor SDK locations.

## Release configuration

The fork uses MSVC, Ninja, Qt 6.11.1 and Inno Setup 7.1.1. Configure a Release build with these options in addition to the upstream dependency paths.

```text
VEYRA_DISPLAY_VERSION=2.2.1-kbm
VEYRA_BUILD_QML_UI=ON
VEYRA_ENABLE_REMOTEPLAY=ON
VEYRA_ENABLE_MOONLIGHT=ON
VEYRA_ENABLE_XBOX=ON
VEYRA_BUILD_VIRTUALCAM_COMPONENTS=OFF
VEYRA_UPDATE_PUBLIC_KEY=
VEYRA_UPDATE_TEST_PORT=
VEYRA_MANUAL_RELEASE_URL=https://github.com/cjdjczym/Veyra-KBMouse/releases
```

Xbox video and audio need libdatachannel with WebSocket and SRTP support. With vcpkg, install `libdatachannel[ws,srtp]` and `nlohmann-json` with a static x64 triplet and the static MSVC runtime. For optional RIFE support, set `VEYRA_ORT_DML_ROOT` to the header directory described in [RIFE DirectML](RIFE_DIRECTML.md).

Build `veyra_qml_ui`, `veyra_portable_launcher` and `veyra_update_worker`. Deploy the QML files and shaders next to the player. Run `windeployqt` from the same Qt installation as the one used to build. See the package manifest for the shipped runtime inventory and corresponding source locations.

For an NVIDIA portable build with NR, enable `VEYRA_ENABLE_EXPERIMENTAL_DLSSNR` at configure time. Before hashing the finished package, run `python scripts/stage-kbm-nvidia-nr.py <official-zip> <staged-versions/2.2.1>` with Python 3.11 or later. It verifies and stages the Community SF and NVIDIA RTX 50 model libraries and Veyra's NGX project configuration against the upstream manifests. Use the NVIDIA portable ZIP from [Veyra 2.2.1](https://github.com/Likely7/Veyra-NRVideo/releases/tag/v2.2.1).

For the installer, run `scripts/package-windows-installer.py --kbm --artifact-root <output-root>` with the staged vendor payload, build directory, Inno Setup compiler, output directory, work directory and log. The two GPU editions each have a separate installation ID. The portable folder uses the same launcher and keeps its versioned payload under `versions/2.2.1`.

The in-app update button opens this fork's release page for manual downloads. The Windows installers are unsigned.

The Default NR v4 portable edition seeds `runtime_local/user-data-2.0.0/qml-preferences.v1.json` with `{"ps5ControlScheme":"default","fullscreenFrameStats":false}` and ships the compact controller card at its root. Existing preference files retain their saved scheme and mouse gains.

## Test the GTA VI control schemes

With Remote Play enabled, build `veyra_ps5_control_scheme_tests` and run `ctest --test-dir <build-directory> -R ps5-control-schemes --output-on-failure`. This checks the sampled DualSense buttons and stick axes, including held keys across a scheme change. With the Qt player enabled, build `veyra_ps5_input_guide_tests` and run `ctest --test-dir <build-directory> -R ps5-input-guide --output-on-failure` to check the visible F1 rows in both schemes, on foot and in vehicles, in both windowed and fullscreen layouts. The UI test needs the matching Qt plugins and media DLLs on its search path.

Build and run `veyra_remoteplay_boundary_tests.exe` to check captured mouse input. It verifies the Win32 raw mouse target belongs to a worker thread and replays motion through the session's 4 ms controller clock with no GUI polling. The cases cover both free look and aim, slow-reporting mice, reversal, stopping, focus loss and capture release. The executable needs the matching media DLLs on its search path.
