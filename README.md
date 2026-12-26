# esp-proxy (XIAO ESP32C3)

Proxy HTTP/HTTPS personal en una Seeed XIAO ESP32C3. Solo se entra por Tailscale
y sale a internet por el Wi-Fi de tu casa.

- Puerto `8080`, solo en la interfaz de Tailscale, con usuario y contraseña.
- `CONNECT` solo al 443 y HTTP solo al 80. No termina TLS.
- Bloquea destinos privados, loopback, link-local, multicast y `100.64.0.0/10`.
- Máximo 2 clientes. Límite por hora: 500 en `sdkconfig.defaults` (`CONFIG_PROXY_MAX_PER_HOUR`).

Versiones fijas: ESP-IDF 5.3.1 (PlatformIO `espressif32@6.9.0`), MicroLink v2.3.0
(`b454b160c47c33d2c59f0230964bfbda0a409945`, copiado en `components/microlink`).

Parche local a MicroLink: en `components/microlink/src/ml_coord.c` (busca `esp-proxy patch`)
el netmap se reserva con su tamaño exacto en vez de duplicar el buffer, para que quepa en la C3.

## Configurar
1. En `tailscale-policy.hujson` pon las IPs de tus equipos y pégalo en la consola de Tailscale
   (ACLs). Léelo antes: cambia tu regla "todo a todo". Menos equipos que vean la placa = menos RAM.
2. En Settings → Keys crea un auth key **con tag `tag:esp-proxy`**, no efímera.
3. `cp src/secrets.h.example src/secrets.h` y llénalo. Está en `.gitignore`; no compartas
   los `.bin`, llevan los secretos.

## Flashear
Borra el firmware actual de la placa.

```bash
pio run -t erase -t upload
```

```bash
pio device monitor
```

## Usar

```bash
curl -x http://IP_TAILSCALE_DE_LA_PLACA:8080 -U usuario https://api.ipify.org
```

Debe responder con la IP pública de tu casa.

## Probar
Lógica HTTP, en la computadora, sin placa:

```bash
cc -Wall -Isrc test/test_http.c src/http.c -o /tmp/t && /tmp/t
```

## Si falla
- `AUTH_FAILED` / estado=7: auth key vencida, mal copiada o sin permiso para el tag.
- `Wi-Fi caido`: SSID o clave; la C3 solo usa 2.4 GHz.
- No aparece el puerto: mantén BOOT al conectar el USB.
- Cambiaste `sdkconfig.defaults`: borra `sdkconfig.xiao` y recompila.
- 407: usuario o clave. 403: puerto o destino bloqueado. 429: límite por hora.

## Límites conocidos
- Con 3 o más descargas HTTPS a la vez hubo errores 502 y el heap mínimo bajó a ~10 KB. Úsalo con 1–2.
- Sin watchdog propio ni reinicio automático si el túnel o el heap se degradan.
- No se probó la prueba de 30 minutos ni apagar y prender el router.
- No hay límite de intentos con contraseña equivocada (solo llega tu tailnet).
