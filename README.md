<p align="center">
  <img src="branding/icon-1024.png" alt="FirePlay" width="160">
</p>

<h1 align="center">FirePlay · Smooth Video Edition</h1>

<p align="center">
  <strong>Watch the videos on your iPhone on the big screen, smoothly.</strong><br>
  A fork of <a href="https://github.com/jimnoneill/FirePlay">FirePlay</a>, the open-source AirPlay receiver for Fire TV,
  tuned for watching video instead of low latency.
</p>

<p align="center">
  <a href="#why-this-fork">Why this fork</a> ·
  <a href="#is-it-for-you">Is it for you?</a> ·
  <a href="#install">Install</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="#build-from-source">Build</a> ·
  <a href="#en-español">Español</a> ·
  <a href="#credits">Credits</a>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Playback%20buffer-1%20second-2ea44f?style=flat-square" alt="1 second playback buffer">
  <img src="https://img.shields.io/badge/Fire%20OS-7%20%28Android%209%29-FF9900?style=flat-square&logo=amazon" alt="Fire OS 7">
  <img src="https://img.shields.io/badge/License-GPL--3.0-blue?style=flat-square" alt="License GPL-3.0">
</p>

---

## Why this fork

Most AirPlay receivers try to show every frame as soon as it arrives. That is
right for games and presentations, but it makes films and series look jerky:
the iPhone sends a 24 fps video in an uneven rhythm, and any hiccup on the
Wi-Fi goes straight to the screen.

This fork makes the opposite trade. **It runs about one second behind the
iPhone, and uses that second to play video steadily**, the way a movie player
does:

- **One-second buffer.** Audio and video wait in a queue, so short network
  pauses don't reach the screen.
- **Even frame pacing.** Frames are shown on a schedule instead of on arrival.
  When the video's frame rate can be recognised, uneven gaps are smoothed out.
- **Sound that stays in sync.** Video follows the audio actually coming out of
  the TV.
- **Sturdier sessions.** Fixes for crashes, reconnections and malformed data
  in the original code.

## Is it for you?

| You want to... | This fork |
|---|---|
| Watch films, series or your own clips from the iPhone | Yes, this is what it is for |
| Send a video from Photos with Share > AirPlay | Yes |
| Listen to music | Yes, music keeps the original path, without the video buffer |
| Play games or use the TV as a live screen | No, the one-second delay gets in the way. Use the [original FirePlay](https://github.com/jimnoneill/FirePlay) |
| Cast Netflix, Disney+, HBO or other DRM content | No, no open receiver can |

Pausing or seeking on the iPhone also takes about a second to show on the TV.

## Status

Version **0.3.1**, tested on a Fire TV Stick 4K Max (1st gen, Fire OS 7) with a
23.98 fps video sent from the Photos app. In a session of more than five
minutes, no frame was late and no audio was lost. Other devices that run
Android 9 or newer should work, but have not been tested with this fork.

Known limits:

- Sound can be slightly off (about 0.2 s) for the first 15 seconds or so,
  until it settles.
- When the iPhone inserts extra frames, pacing falls back to the iPhone's own
  timing for a moment.

Both are being worked on in the **0.3.3 beta**, which is developed in its own
branch.

## Install

This fork has no prebuilt download yet, so for now you need to
[build it from source](#build-from-source). Then, with ADB debugging enabled on
the Fire TV:

```bash
adb connect <fire-tv-ip>:5555
adb install -r app/build/outputs/apk/release/app-release.apk
```

If the original FirePlay is already installed, uninstall it first: both use the
same app ID but are signed with different keys.

### Use it

1. Open FirePlay on the Fire TV.
2. On the iPhone, open Photos, pick a video and tap **Share > AirPlay**.
3. Choose **FirePlay TV**.

## How it works

```
  iPhone                        Fire TV
  ------                        -------------------------------------------
  H.264 video  --> queue (1 s) --> AMediaCodec --> paced release --> screen
  AAC audio    --> queue (1 s) --> AMediaCodec --> AAudio ---------> sound
                                                     |
                                    video follows <--+
```

- `playout_clock.h` turns the iPhone's timestamps into display times, smooths
  the cadence and follows the audio clock.
- `compressed_queue.h` holds the compressed audio and video. If video backs up
  it slows the sender down instead of dropping frames.
- `playout.cpp` ties both streams together and writes one line of playback
  statistics per second to logcat (`FirePlay-stats`), with no names, addresses
  or media content.
- `video_renderer_mediacodec.cpp` decodes in hardware and gives each frame the
  time at which it should appear.

The protocol layer under `lib-uxplay/` is a vendored, modified copy of
[FDH2/UxPlay](https://github.com/FDH2/UxPlay). It handles pairing, RTP and
clock sync. Discovery uses [JmDNS](https://github.com/jmdns/jmdns).

## Build from source

You need JDK 17, Gradle 8.7, the Android SDK (platform 34), NDK r27 and
CMake 3.22.1. The prebuilt OpenSSL libraries are not in the repository, so copy
them from [KDAB/android_openssl](https://github.com/KDAB/android_openssl):

```bash
git clone https://github.com/SamuelBalbas/FirePlay
git clone --depth 1 https://github.com/KDAB/android_openssl kdab-ssl
cd FirePlay
for abi in armeabi-v7a arm64-v8a; do
  mkdir -p third_party/android_openssl/ssl_3/$abi
  cp ../kdab-ssl/ssl_3/$abi/libcrypto.a third_party/android_openssl/ssl_3/$abi/
done
gradle :app:assembleRelease
```

The buffer length is a build option. For example, for two seconds:

```bash
gradle :app:assembleRelease -PfireplayBufferMs=2000
```

The APK includes `armeabi-v7a` and `arm64-v8a`.

## En español

**Esta versión de FirePlay está pensada para ver vídeos del iPhone en la tele
con fluidez, cuando la latencia no es un problema.**

En lugar de mostrar cada fotograma en cuanto llega, guarda un segundo de vídeo
y sonido y lo reproduce a un ritmo constante, como un reproductor de películas.
A cambio, la tele va alrededor de un segundo por detrás del iPhone.

- **Ideal para** películas, series y tus propios vídeos.
- **No recomendada para** juegos ni para usar la tele como pantalla en directo.
- **No reproduce** contenido con DRM, como Netflix o Disney+.

Para usarla, abre FirePlay en el Fire TV. En el iPhone, entra en Fotos, elige un
vídeo, pulsa **Compartir > AirPlay** y selecciona **FirePlay TV**.

## Credits

This project stands on top of other people's work:

- [jimnoneill/FirePlay](https://github.com/jimnoneill/FirePlay), the original
  app this fork is based on.
- [FDH2/UxPlay](https://github.com/FDH2/UxPlay), the AirPlay 2 protocol
  stack, vendored under `lib-uxplay/` (GPL-3).
- [macosforge/alac](https://github.com/macosforge/alac), Apple's
  open-source ALAC decoder (APSL).
- [KDAB/android_openssl](https://github.com/KDAB/android_openssl), prebuilt
  OpenSSL for Android.
- [libimobiledevice/libplist](https://github.com/libimobiledevice/libplist),
  the Apple property list parser (LGPL-2.1).
- [jmdns/jmdns](https://github.com/jmdns/jmdns), Apple-compatible Bonjour
  in pure Java.

## Legal posture

I'm not a lawyer and this is not legal advice. It's a description of what
this project does and doesn't do, in case someone ever asks.

FirePlay contains no Apple code, no Apple-signed binaries, no Apple SDK,
and no files redistributed from Apple's developer resources. The protocol
implementation under `lib-uxplay/` is vendored from
[FDH2/UxPlay](https://github.com/FDH2/UxPlay), a GPL-3 clean-room reverse
engineering project that has been public on GitHub since 2020. The ALAC
decoder is Apple's own open-source release under the APSL. OpenSSL,
libplist, and JmDNS are their respective upstream licenses. The Kotlin
and native C glue code in this repo is GPL-3 via UxPlay.

The project does not attempt to circumvent any DRM. FairPlay-protected
content from Netflix, Disney+, HBO, and anything else that asks the
receiver to prove a FairPlay license cannot play through FirePlay, and
that is by design. If those services played through a non-Apple
receiver, that would be a DRM bypass. They don't, and this project
doesn't try to make them.

FirePlay is an interoperability tool. It exists to let an Android or
Fire OS device act as a generic AirPlay 2 receiver for content the user
already has the right to watch or listen to. Photos from your own camera
roll, music you own or subscribe to, videos from apps that cast without
DRM. That's the whole scope.

"AirPlay" appears in this README as a descriptive term for the
Apple-defined protocol this receiver speaks. No Apple trademarks or logos
are used in branding. The app is not distributed on the Amazon Appstore,
and any future store distribution (F-Droid, direct APK) will carry the
same posture.

If you're Apple and you have concerns, open an issue. I'd rather have
the conversation than a surprise DMCA.

## Support

Donations go to the author of the original FirePlay, whose work made this fork
possible.

If FirePlay saved you the AirReceiver subscription, or if you just think
open-source AirPlay on Android should exist, contributions toward keeping
it maintained are welcome.

<p align="center">
  <a href="https://paypal.me/jimnoneill"><img src="https://img.shields.io/badge/Donate-PayPal-00457C?style=for-the-badge&logo=paypal" alt="Donate via PayPal"></a>
</p>

## License

GPL-3.0, inherited from UxPlay. See [LICENSE](LICENSE).
