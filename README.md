<p align="center">
  <img src="branding/icon-1024.png" alt="FirePlay" width="140">
</p>

<h1 align="center">FirePlay · Vídeo fluido</h1>

Este proyecto es un fork de [FirePlay](https://github.com/jimnoneill/FirePlay),
un receptor AirPlay de código abierto para Fire TV creado por jimnoneill.

## Propósito del fork

Ver en la tele los vídeos del iPhone **con fluidez, cuando la latencia no es un
problema**.

En lugar de mostrar cada fotograma en cuanto llega, esta versión guarda un
segundo de vídeo y sonido y lo reproduce a un ritmo constante. A cambio, la tele
va alrededor de un segundo por detrás del iPhone.

- **Ideal para** películas, series y tus propios vídeos.
- **No recomendada para** juegos ni para usar la tele como pantalla en directo.
- **No reproduce** contenido con DRM, como Netflix o Disney+.

Probada en un Fire TV Stick 4K Max (1.ª generación, Fire OS 7).

## Instalación

Por ahora no hay un APK para descargar, así que hay que compilarlo.

### 1. Compilar

Necesitas JDK 17, Gradle 8.7, Android SDK (plataforma 34), NDK r27 y
CMake 3.22.1. Ejecuta estos comandos en una terminal Bash:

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

### 2. Instalar en el Fire TV

Activa la depuración ADB en las opciones de desarrollador del Fire TV y ejecuta:

```bash
adb connect <ip-del-fire-tv>:5555
adb install -r app/build/outputs/apk/release/app-release.apk
```

Si ya tienes instalado el FirePlay original, desinstálalo antes: las dos
versiones no pueden convivir.

### 3. Usar

1. Abre FirePlay en el Fire TV.
2. En el iPhone, abre Fotos, elige un vídeo y pulsa **Compartir > AirPlay**.
3. Selecciona **FirePlay TV**.

## Créditos y licencia

Basado en [FirePlay](https://github.com/jimnoneill/FirePlay) y
[UxPlay](https://github.com/FDH2/UxPlay). Licencia GPL-3.0; consulta
[LICENSE](LICENSE).
