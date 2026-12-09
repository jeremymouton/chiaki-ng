# Building ChiakiVibe for Android TV

The project has a sideloadable Android TV build for ARM devices, including Chromecast with Google TV. It shows the ChiakiVibe menu from `gui/src/tv` in a WebView and plays the stream with Android hardware video decoding. Picture settings, frame-generation controls, and RTX Video are desktop features.

Install JDK 17, Python 3 with the `protobuf` package, `protoc`, Perl, and Make. Use Android Studio's SDK Manager or `sdkmanager` to install Android SDK Platform 35, Build Tools 34.0.0, NDK 28.2.13676358, and CMake 3.22.1. Set `ANDROID_HOME` to that SDK.

Run these commands from the repository root.

```sh
git submodule update --init third-party/curl third-party/nanopb third-party/gf-complete third-party/jerasure
cd android
./gradlew :app:assembleVibeTv
```

The debug-signed APK is at `app/build/outputs/apk/vibeTv/app-vibeTv.apk`. With your TV connected to ADB, install the APK.

```sh
adb install -r app/build/outputs/apk/vibeTv/app-vibeTv.apk
```

Open **ChiakiVibe** from the device's apps list. Its package is `com.metallic.chiaki.vibe.tv`, so it can install alongside the regular Android build.
