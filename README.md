# USB Sniffer (RP2040)

Analizador pasivo de USB Full-Speed sobre **Raspberry Pi Pico / RP2040**, orientado
al análisis de tráfico ESC/POS de impresoras térmicas.

Es una adaptación (port) de **[USB Sniffer Lite](https://github.com/ataradov/usb-sniffer-lite)**
de Alex Taradov al core [`arduino-pico`](https://github.com/earlephilhower/arduino-pico)
de Earle Philhower, con salida de usuario por UART y soporte para placas con LED
simple o NeoPixel.

## Características

- Captura **pasiva** de USB **Full-Speed** en un tap sobre GPIO10 (DP) / GPIO11 (DM).
  Solo escucha el bus: no intercepta, no reinyecta y no altera el tráfico.
- Decodificación en el **core 1** del RP2040 mediante PIO; el core 0 gestiona los
  comandos del analista.
- Reloj de sistema fijado a **120 MHz** (requerido por el timing del PIO en `capture.c`).
- Salida y comandos por **UART0** (`Serial1`, GP0/GP1) para dejar el USB nativo
  libre para el flasheo con `picotool`.
- **Filtro ESC/POS**: en vez de un dump tipo Wireshark, el UART emite únicamente
  el payload de las transacciones host → impresora (OUT a endpoint bulk ≠ 0).
  Sin SOFs, sin transferencias de control, sin respuestas IN ni metadatos.
- **Modo continuo**: arranca capturando solo y se re-arma cada 250 ms, sin
  intervención del usuario.

## Uso

Al encender empieza a capturar; los bytes del ticket salen por el UART en crudo.
Para reconfigurar en campo hay que **pausar primero** con `p`:

| Tecla | Efecto |
|-------|--------|
| `p`   | Pausa la captura (LED ámbar sólido) |
| `s`   | Reanuda la captura (LED parpadeando 1 Hz) |
| `h`   | Menú de ayuda y ajustes actuales |
| `e`   | Alterna velocidad de captura (Full / Low) |
| `g`   | Alterna trigger externo (GPIO18) |
| `l`   | Cicla el límite de paquetes por ciclo |

> El eco de los comandos está **suprimido mientras captura**, para que el stream de
> payload no se contamine. En pausa el eco se activa y se puede teclear con normalidad.

### Duplicados

El filtro emite el payload al ver el `DATA0`/`DATA1`, sin esperar el `ACK`. Si la
impresora responde `NAK` y el host reintenta, el mismo bloque aparecerá dos veces.
Es deliberado: duplicar de forma visible (y limpiable en post) es preferible a perder
bytes en silencio.

## Placas soportadas

| Entorno PlatformIO | Placa                 | LED                          |
|--------------------|-----------------------|------------------------------|
| `env:pico`         | Raspberry Pi Pico     | LED simple en GP25 (on/off)  |
| `env:pico_zero`    | Waveshare RP2040-Zero | WS2812 NeoPixel en GP16       |

## Compilar y flashear

```bash
# Pico estándar
pio run -e pico -t upload

# Waveshare RP2040-Zero
pio run -e pico_zero -t upload
```

El protocolo de flasheo es `picotool`. Monitor serie a `115200` baudios.

## Conexión del tap (USB Full-Speed)

Se conecta directamente al bus a analizar:

- **DP** → GPIO10
- **DM** → GPIO11
- **GND** común con el bus USB bajo análisis

> Tap físico: soldadura directa con pigtails cortos y GND del bus en común.

## Estructura

- `src/capture.c`, `hal_gpio.h`, `pio_asm.h` — núcleo de captura (upstream, BSD-3).
- `src/main.cpp`, `display.c`, `globals.c` — adaptación, I/O de usuario y LED.
- `platformio.ini` — usa el fork de maxgerhardt para acceder al Pico-SDK.

## Licencia

[BSD 3-Clause](LICENSE).

- Copyright (c) 2021-2022, Alex Taradov — USB Sniffer Lite (upstream).
- Copyright (c) 2026, Adan Ortiz — adaptación a RP2040 / USB SNIFFER.
