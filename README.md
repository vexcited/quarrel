## Usage

Quarrel is currently WIP so it is only supported through building from source, on macOS, Linux and Windows, x86-64 and arm64.

```sh
git clone https://code.vexcited.com/quarrel/quarrel
# mirror: https://github.com/vexcited/quarrel

make
make run
make install # to /Applications on macOS, ~/.local on Linux, %LOCALAPPDATA%\Programs\Quarrel on Windows
```

Quarrel is C2y, it builds with clang 22 or later.

### macOS

- Video in calls is H.264 through VideoToolbox. Screens and windows are shared through ScreenCaptureKit, with what they play. Quarrel lists them itself once it is allowed to record the screen, and the system's own picker remains as another way to choose.

### Linux

Quarrel runs on Wayland through civue, and needs what civue needs, see its README, with:

```sh
# arch linux
sudo pacman -S clang lld cmake ninja curl libsecret pipewire wireplumber libjpeg-turbo libsndfile opus openssl zstd ffmpeg

# ubuntu
sudo apt install clang lld cmake ninja-build libcurl4-openssl-dev libsecret-1-dev \
  libpipewire-0.3-dev libturbojpeg0-dev libsndfile1-dev libopus-dev libssl-dev libzstd-dev \
  libavcodec-dev libavutil-dev

# fedora
sudo dnf install clang lld cmake ninja-build libcurl-devel libsecret-devel pipewire-devel \
  turbojpeg-devel libsndfile-devel opus-devel openssl-devel libzstd-devel \
  libavcodec-free-devel libavutil-free-devel openh264
sudo dnf swap libcurl-minimal libcurl
```

- The build is for the machine it runs on, `-march=native` on x86-64 and `-mcpu=native` on arm64, with link time optimization through lld when it is installed. civue draws on the CPU, with AVX2 where there is on x86-64 and NEON on arm64, where a native build adds what the core has past it: the atomics of ARMv8.1 and the dot products the noise suppression multiplies with. `cmake -DQUARREL_NATIVE=OFF` builds for any processor of the architecture, and `-DQUARREL_LTO=OFF` links faster.
- `make install` copies Quarrel with its desktop entry and its icon, drawn from the layers of the macOS one. `make bundle` writes an AppImage, a deb and an rpm to `build/bundle/dist`, from a build for any processor of the architecture. It needs `rsvg-convert`, `patchelf`, `dpkg-deb` and `rpmbuild`, and downloads `appimagetool` when there is none. The packages link what the machine that built them has: build on the oldest distribution they should run on, and the deb on a Debian for it to declare its dependencies.
- Tokens are kept by the Secret Service, as GNOME Keyring or KWallet provide it: without one, Quarrel logs in again at every launch.
- Sound and cameras go through PipeWire. Echo cancellation is PipeWire's own module, with WebRTC's canceller.
- Cameras that film in JPEG, as most do at 720p, need libturbojpeg.
- Video in calls is H.264 through libavcodec, encoded and decoded on the CPU: with x264 where the distribution builds it in, with OpenH264 on Fedora, which installs it from Cisco's repository.
- Screens and windows are shared through the desktop portal, `org.freedesktop.portal.ScreenCast`, whose picker is the desktop's own, and their pictures come over PipeWire. What other applications play is shared with them, without what Quarrel plays itself.
- Fedora's `libcurl-minimal` has no WebSocket, which Discord's gateway is: Quarrel needs the whole `libcurl`.
- Notifications go to the desktop's own server, over `org.freedesktop.Notifications`. Their sound and the sounds of a call come from a pack in the binary, Discord's or Fluxer's, or from a file of the user's for each. They play through ciren, which reads their mp3 with libsndfile, 1.1 or later. A call in a private channel rings, and its notification has a button to answer and one to decline where the server shows buttons.

### Windows

Quarrel runs on Windows 10 and 11 through civue, and builds in the CLANGARM64 shell of MSYS2 on arm64, or its CLANG64 shell on x86-64. It needs what civue needs, see its README, with:

```sh
pacman -S make $MINGW_PACKAGE_PREFIX-{clang,lld,cmake,ninja,pkgconf,curl,openssl,opus,zstd}
```

- The build is for the machine it runs on, as on Linux.
- `make install` copies Quarrel with the DLLs it needs, the WebView2 loader and curl's certificates to `%LOCALAPPDATA%\Programs\Quarrel`, and adds it to the Start menu. `make uninstall` takes them back.
- Tokens are kept by the Credential Manager, as generic credentials named `Quarrel/<key>`. A value too large for one is sealed to the user with DPAPI, in `%APPDATA%\Quarrel`. Preferences are under `HKCU\Software\Quarrel`, caches in `%LOCALAPPDATA%\Quarrel`.
- Sound goes through WASAPI, as a communications stream: echo cancellation is the device's own, or Voice Clarity's on Windows 11 where the device has none, the canceller told which speakers the call plays to. Windows 10 with a device that has none cancels no echo. The microphone needs desktop apps to be allowed it, in Settings, Privacy & security, Microphone.
- Cameras go through Media Foundation.
- Video in calls is H.264 through Media Foundation's own encoder and decoder, on the CPU.
- Screens and windows are shared through Windows.Graphics.Capture, with the system's own picker. A screen is shared with what the machine plays, without what Quarrel plays itself, and a window with what its own process plays: this sound needs Windows 10 2004 or later.
- Notifications are the system's toasts, pressed through a COM class Quarrel registers for itself under `HKCU\Software\Classes`. A call in a private channel rings with a notification that has a button to answer and one to decline.

## License

Quarrel is licensed under the [GPL-3.0](LICENSE).

## Credits

- The Unicode emoji are [Twemoji](https://github.com/jdecked/twemoji), its graphics licensed under [CC-BY 4.0](https://creativecommons.org/licenses/by/4.0/).
- The sounds of the Fluxer pack are [Fluxer](https://github.com/fluxerapp/fluxer)'s, copyright Fluxer Platform AB, licensed under the [AGPL-3.0](assets/fluxer/LICENSE). See [assets/fluxer](assets/fluxer/README.md).
- Discord's name and logo are trademarks of Discord Inc. Its sounds, server template icons and server tag badges are copyright Discord Inc., see [assets/discord](assets/discord/README.md). Quarrel is not affiliated with or endorsed by Discord.
