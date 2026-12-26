# c3-proxy

Proxy HTTP/HTTPS sobre una Seeed XIAO ESP32C3. Permite salir a internet con la IP de tu casa desde cualquier equipo autorizado de tu tailnet, sin abrir puertos en el router.

![Tu equipo llega por Tailscale a la ESP32C3, que sale a internet por el Wi-Fi de casa](docs/arquitectura.svg)

## Características

- Escucha solo en la interfaz de Tailscale; no responde desde la LAN.
- Autenticación `Proxy-Authorization: Basic`.
- HTTPS por `CONNECT` sin terminar TLS, y HTTP plano.
- Rechaza destinos privados, loopback, link-local, multicast y `100.64.0.0/10`, validando la IP ya resuelta.
- 2 conexiones simultáneas, 15 s para conectar, 60 s de inactividad.
- Límite de requests por hora.

## Flujo de un request

<p align="center">
  <img src="docs/flujo.svg" width="460" alt="Validaciones de cada request y el código de error de cada una">
</p>

## Requisitos

- Seeed XIAO ESP32C3
- [PlatformIO Core](https://docs.platformio.org/en/latest/core/index.html)
- Red Wi-Fi de 2.4 GHz
- Cuenta de Tailscale con acceso a la consola de administración

## Instalación

### 1. Tailscale

1. En `tailscale-policy.hujson`, sustituye las IPs de ejemplo por las de los equipos que usarán el proxy.
2. Intégralo en la política de tu tailnet (**Access controls**). Reemplaza las reglas `grants`/`acls` actuales, así que revísalo antes de guardar.
3. En **Settings → Keys**, genera un auth key con el tag `tag:esp-proxy`, no efímero.

La política limita qué equipos ven la placa, lo que además reduce su consumo de memoria.

### 2. Credenciales

```bash
cp src/secrets.h.example src/secrets.h
```

Completa Wi-Fi, auth key, usuario y contraseña del proxy. `secrets.h` está excluido de git. Los binarios compilados contienen estos valores: no los compartas.

### 3. Flashear

El primer comando borra el firmware actual de la placa.

```bash
pio run -t erase -t upload
```

```bash
pio device monitor
```

La placa está lista cuando el log muestra `tailnet CONECTADO ip=...`.

## Uso

```bash
curl -x http://IP_TAILSCALE:8080 -U usuario https://api.ipify.org
```

La respuesta debe ser la IP pública de tu casa.

## Configuración

| Opción | Valor en este repo | Descripción |
|---|---|---|
| `CONFIG_PROXY_MAX_PER_HOUR` | 500 | Requests autenticados por hora (1–500) |
| `CONFIG_PROXY_CONNECT_PORT` | 443 | Puerto permitido para `CONNECT` |
| `CONFIG_PROXY_HTTP_PORT` | 80 | Puerto permitido para HTTP |

Se ajustan en `sdkconfig.defaults`. Después de cambiarlo, borra `sdkconfig.xiao` y recompila.

## Rendimiento

Mediciones en una red doméstica con conexión Tailscale directa. Los resultados dependen de la red.

| Métrica | Por el proxy | Directo |
|---|---|---|
| Latencia HTTPS (mediana) | 281 ms | 214 ms |
| Latencia HTTP (mediana) | 241 ms | 155 ms |
| Descarga | 43–101 KB/s | n/d |
| Subida | 99 KB/s | n/d |

## Solución de problemas

| Síntoma | Causa probable |
|---|---|
| `AUTH_FAILED` o `estado=7` | Auth key vencida, mal copiada o sin permiso para el tag |
| `Wi-Fi caido` | SSID o contraseña incorrectos, o red de 5 GHz |
| No aparece el puerto USB | Mantén `BOOT` presionado al conectar |
| `407` | Usuario o contraseña incorrectos |
| `403` | Puerto o destino no permitido |
| `429` | Límite por hora alcanzado |
| `502` / `504` | Falló la conexión con el destino o no respondió a tiempo |

## Limitaciones

- Pensado para uso personal y ligero. Con 3 o más descargas HTTPS simultáneas aparecieron errores `502` y el heap libre mínimo bajó a unos 10 KB.
- No se reinicia solo si el túnel o la memoria se degradan.
- No limita los intentos de autenticación fallidos.
- Sin validar: funcionamiento continuo de 30 minutos o más y recuperación tras reiniciar el router.

## Desarrollo

La lógica HTTP (`src/http.c`) no depende de ESP-IDF y se prueba en la computadora:

```bash
cc -Wall -Isrc test/test_http.c src/http.c -o /tmp/t && /tmp/t
```

Versiones fijadas: ESP-IDF 5.3.1 (`espressif32@6.9.0`) y [MicroLink](https://github.com/CamM2325/microlink) v2.3.0 (`b454b160c47c33d2c59f0230964bfbda0a409945`), incluido en `components/microlink`.

MicroLink lleva un cambio local en `ml_coord.c`, marcado como `esp-proxy patch`: reserva el netmap con su tamaño exacto para que quepa en la memoria de la C3.

## Créditos

[MicroLink](components/microlink/LICENSE) (MIT) y [wireguard-lwip](components/microlink/components/wireguard_lwip/LICENSE) (BSD-3-Clause).
