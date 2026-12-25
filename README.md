![DragonCam](media/banner-2400.png)

# DragonCam

**Use your Android phone as a camera and microphone in OBS Studio 33 (Windows)**, over Wi-Fi or a USB cable, with several phones at once. Camera, resolution, zoom, light and focus are set from OBS.

> Unofficial third-party plugin by RedDragonNode. It is not made or endorsed by the OBS Project.

**[⬇ Download](https://github.com/RedDragonNode/DragonCam/releases/latest)** · [Report a bug](https://github.com/RedDragonNode/DragonCam/issues)

DragonCam has two parts, both in this repository:

- the **OBS plugin** (`src/`): a source “DragonCam (phone camera)”,
- the **DragonCam app** for Android 8 or newer (`android/`), as an APK on the [Releases](https://github.com/RedDragonNode/DragonCam/releases) page.

## What it does

- **Easy to connect**: the app finds every DragonCam source on the Wi-Fi and over USB by itself; tap one and the picture is in OBS. Or scan the QR code that the source shows while no phone is connected. The app connects again by itself after a drop, and to the last source when it starts.
- **Wi-Fi or USB**: over USB the plugin sets up the link with `adb reverse` by itself (needs the Android platform tools on the PC and USB debugging on the phone). USB is steadier and does not need the firewall.
- **Several phones**: add one DragonCam source per phone. Every source has its own port.
- **Controlled from OBS** (source properties): camera (rear, front, wide, tele …, as the phone offers them), resolution up to 4K, 24–60 fps (as the camera allows), bitrate, H.264 or HEVC, zoom (also below 1× on wide cameras), torch, focus (auto or infinity), video stabilisation.
- **Sound**: the phone's microphone, mono or stereo, as the source's audio.
- **Picture**: turns upright by itself as you hold the phone, or a fixed orientation; mirror; “low delay” mode; hardware decoding on the graphics card (D3D11), software decoding as fallback.
- **Status**: the source properties show the phone, resolution, frame rate, delay, battery and temperature. “Only send while visible” saves battery for phones in scenes that are not on air.
- **New OBS 33 plugin layout** (`plugins\dragoncam\`), so OBS does not mark it as a legacy plugin.

## Install

### On the PC

Download the newest release from [Releases](https://github.com/RedDragonNode/DragonCam/releases).

**Installer (recommended for a normal OBS install):** run `dragoncam-<version>-windows-x64-installer.exe`. It installs into `C:\ProgramData\obs-studio\plugins\dragoncam\`; for a portable OBS choose `<OBS folder>\plugins\dragoncam` instead. It asks for admin rights, warns while OBS is running, and DragonCam can be removed again in Windows' "Apps & features". The installer is not code-signed, so Windows SmartScreen may warn ("More info" → "Run anyway"). If you prefer, use the ZIP.

**ZIP:** copy the folder `dragoncam` from the ZIP into the OBS plugins folder:

- Normal install: `C:\ProgramData\obs-studio\plugins\dragoncam\` (`dragoncam.dll` and `data\`)
- Portable OBS: `<OBS>\plugins\dragoncam\`

### On the phone

1. Download `dragoncam-app-<version>.apk` from [Releases](https://github.com/RedDragonNode/DragonCam/releases) on the phone and open it. Android asks once to allow installing apps from this source.
2. Samsung phones with **Auto Blocker** (Settings → Security and privacy → Auto Blocker) block apps from outside the stores and USB debugging. Turn it off to install (and for USB).
3. Open DragonCam and allow camera and microphone.

## Use

1. In OBS, add the source **DragonCam (phone camera)** to a scene. It shows a QR code and the PC's addresses.
2. In the app, tap the source in the list, or tap **Scan QR code**.
3. Change camera, resolution, zoom and so on in the source properties. **Tools → DragonCam (phone camera)** has the USB settings and the app download.

**Wi-Fi**: phone and PC must be on the same network. When OBS listens for the first time, Windows Firewall asks: allow OBS on **private** networks. Guest Wi-Fi networks often keep devices apart, then use USB.

**USB**: install the [Android platform tools](https://developer.android.com/tools/releases/platform-tools) (adb) on the PC; DragonCam finds `adb.exe` in the PATH, the Android SDK folder, or the path you set under Tools → DragonCam. On the phone turn on Developer options → **USB debugging**, plug it in and tap “Allow”.

**Good to know**

- The app sends while it is open; keep it in front (the screen stays on, “Screen dark” turns it black). Android stops the camera when you leave the app.
- Frame rates and resolutions depend on the phone: if one is not offered by the camera, the nearest one is used.
- Lying flat on a table, the phone cannot tell how it is turned: choose a fixed orientation in the source properties.

## Protocol and ports

The plugin listens; the app connects. UDP and TCP port 47479 are used for finding sources, TCP 47480 and up for the sources (one each). The protocol is described in [docs/protocol.md](docs/protocol.md).

## Other Dragon plugins

DragonCam works on its own. **DragonNest** shows it with its updates; with **DragonCast**, DragonCam sources can be used in DragonCast canvases like any other source.

## Building

**Plugin**: [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate) build system (OBS 33.0.3, Qt 6). It links against FFmpeg from obs-deps (libavcodec, libavutil, libswscale), which OBS ships, and uses nlohmann/json from obs-deps.

```
cmake --preset windows-x64
cmake --build build_x64 --config RelWithDebInfo
```

The installer is built with [Inno Setup 6](https://jrsoftware.org/isinfo.php) from `installer/dragoncam.iss`; it lands in `release/`:

```
ISCC.exe /DVersion=1.0.0 installer\dragoncam.iss
```

**App**: Kotlin, Camera2 and MediaCodec, minimum Android 8 (API 26). Needs JDK 17 and the Android SDK (platform 35).

```
cd android
gradlew assembleDebug
```

A release build is signed when `android/keystore.properties` (not in git) names the key: `storeFile`, `storePassword`, `keyAlias`, `keyPassword`. The app uses [ZXing Android Embedded](https://github.com/journeyapps/zxing-android-embedded) (Apache 2.0) for the QR scanner. The plugin's QR code encoder (`src/qrcode.cpp`) is written for DragonCam from the QR code standard.

## Use of AI

This plugin and app were developed with the help of Claude Code (Anthropic), an AI coding assistant, which wrote large parts of the source code according to RedDragonNode's specifications. RedDragonNode defined the features, tested every version in OBS and on phones and decides what goes into a release.

## License

GPL v2 or later, see [LICENSE](LICENSE).

---

## Deutsch

**Das Android-Handy als Kamera und Mikrofon in OBS Studio 33 (Windows)**: über WLAN oder USB-Kabel, mehrere Handys gleichzeitig. Kamera, Auflösung, Zoom, Licht und Fokus stellst du in OBS ein.

> DragonCam ist ein inoffizielles Drittanbieter-Plugin von RedDragonNode. Es stammt nicht vom OBS Project und wird von dort weder unterstützt noch empfohlen.

- **Einfach verbinden**: Die App findet jede DragonCam-Quelle im WLAN und per USB von selbst. Antippen, und das Bild ist in OBS. Oder den QR-Code scannen, den die Quelle zeigt.
- **WLAN oder USB**: Für USB richtet das Plugin die Verbindung per `adb reverse` selbst ein (Android Platform-Tools auf dem PC, USB-Debugging auf dem Handy).
- **Mehrere Handys**: pro Handy eine DragonCam-Quelle.
- **Aus OBS steuerbar**: Kamera, Auflösung bis 4K, Bilder pro Sekunde, Bitrate, H.264 oder HEVC, Zoom, Licht, Fokus, Bildstabilisierung, Ton mono oder stereo.
- **Neues Plugin-Layout von OBS 33** (`plugins\dragoncam\`), daher keine „Legacy“-Markierung.

**Installation**: Plugin mit dem Installer oder als ZIP (siehe oben). Die App als APK aus den Releases auf dem Handy öffnen und installieren. Bei Samsung muss dafür die „Automatische Sperre“ (Einstellungen → Sicherheit und Datenschutz) aus sein.

**Benutzung**: In OBS die Quelle **DragonCam (Handy-Kamera)** hinzufügen, in der App die Quelle antippen oder den QR-Code scannen. Für WLAN beim ersten Start OBS in der Windows-Firewall für private Netzwerke zulassen. Einstellungen für USB unter **Werkzeuge → DragonCam (Handy-Kamera)**.
