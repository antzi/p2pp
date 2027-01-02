# Third-party components and licenses

Peeria itself is licensed under the GNU General Public License v3.0 or later
(see `LICENSE`). The Android build uses the following free-software components.
See [`ENDORSEMENTS.md`](ENDORSEMENTS.md) for project links, endorsements and
software-freedom posters.

| Component | Version | License | Source / build origin |
|---|---|---|---|
| [Qt](https://www.qt.io/) (QtBase, QtDeclarative, QtMultimedia, QtSvg, QtImageFormats, QtShaders) | 6.10.2 | LGPL-3.0-only / GPL-3.0-only (Qt dual license; Peeria uses GPLv3) | Built from source in CI/F-Droid from `qt/qt5` tag `v6.10.2` (modules in `qtbase`, `qtdeclarative`, `qtmultimedia`, `qtsvg`, `qtimageformats`, `qtshadertools`) |
| [OpenSSL](https://www.openssl.org/) | 3.0.22 | Apache-2.0 | Built from source by `scripts/build-android-openssl.sh` (`openssl/openssl` tag `openssl-3.0.22`); no prebuilt `.so` files are tracked |
| [libsodium](https://libsodium.org/) | via `libsodium-cmake` commit `cfebfd3da486d5a86c644c8b47067e5411c7599c` | ISC | Source fetched by CMake `FetchContent` and compiled for Android; system package optional on Linux |
| [SQLite](https://sqlite.org/) | bundled amalgamation `third_party/sqlite3` | Public domain | Bundled source (`sqlite3.c`/`sqlite3.h`) |
| [miniupnpc](https://miniupnp.tuxfamily.org/) | bundled `third_party/miniupnpc` | BSD-3-Clause | Bundled source (not built for Android, where `upnp_stub.c` is used) |
| [libutp](https://github.com/bittorrent/libutp) | bundled `third_party/libutp` | MIT | Bundled source for opt-in BEP-29 uTP transport; license text in `third_party/libutp/LICENSE` |
| [qrcodegen](https://www.nayuki.io/page/qr-code-generator-library) | bundled `third_party/qrcodegen` | MIT | Bundled source; license text in `third_party/qrcodegen/LICENSE` |
| [qrcodejs](https://github.com/kazuhikoarase/qrcode-generator) | bundled `third_party/qrcodejs` | MIT | Bundled source; license text in `third_party/qrcodejs/LICENSE` |
| [AndroidX Core](https://developer.android.com/jetpack/androidx) | 1.16.0 | Apache-2.0 | Google Maven (`androidx.core:core`) |
| [ZXing Core](https://github.com/zxing/zxing) | 3.5.3 | Apache-2.0 | Maven Central (`com.google.zxing:core`, pure Java QR decoder, no native libraries) |
| Android SDK / NDK / [Gradle](https://gradle.org/) / Android Gradle Plugin | SDK 36, build-tools 36.0.0, NDK 28.2.13676358, Gradle 8.11.1, AGP 8.10.1 | Apache-2.0 / Gradle Apache-2.0 / AGP Apache-2.0 | Build-time tools only; official Android SDK/NDK and trusted Google Maven/Maven Central repositories |

No proprietary advertising, analytics, tracking, Google Play Services, Firebase or
Crashlytics libraries are included. `android/prebuilt/` is gitignored and is
always generated from source by `scripts/build-android-openssl.sh` (the release
workflow and Android CI build it from the checksum-verified OpenSSL tarball).
