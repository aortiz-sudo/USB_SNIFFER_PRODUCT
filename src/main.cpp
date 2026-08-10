// USB Sniffer Lite (RP2040) - canal unico por UART0 (GP0/GP1).
//
// Toda la I/O del usuario va por Serial1 (UART0): tanto los comandos
// que escribe el analista (SERIAL TX -> GP1) como la salida del sniffer
// (GP0 -> SERIAL RX). El USB nativo del Pico solo se usa para que picotool 
// pueda reiniciarla a BOOTSEL al flashear.
//
// Multicore (montado por capture.c, no por nosotros):
//   - capture_init() lanza core 1 con su propio handshake bootrom.
//   - capture_command(c) en core 0 empuja c a SIO->FIFO_WR.
//   - core 1 corre core1_main() y consume comandos via SIO->FIFO_RD.
//   - display_*() corre en core 1 y escribe a Serial1 a traves de
//     sniffer_write(); el mutex serializa con los prints de core 0.
//
// LED (abstraido via USE_NEOPIXEL en platformio.ini):
//   - [env:pico]      -> LED simple en GP25 (on/off).
//   - [env:pico_zero] -> WS2812 NeoPixel en GP16 (color real).
// Patron:
//   - 5 destellos azules al boot (chequeo visual de setup()).
//   - Heartbeat 1 Hz verde mientras esta capturando.
//   - Solido ambar si se pauso (pulsando 'p').

#include <Arduino.h>
#include <pico/mutex.h>
#include <pico/time.h>
#include <hardware/irq.h>
#include <hardware/structs/sio.h>
#include <hardware/sync.h>
#include <hardware/watchdog.h>
#include "capture.h"

static mutex_t g_uart_mutex;

// Watchdog: un timer hardware dispara cada 200 ms una IRQ que comprueba
// si los dos cores estan progresando (heartbeats). Si alguno lleva >5 s
// quieto, dejamos de alimentar el watchdog y el chip se resetea a los 8 s.
//
// g_core1_heartbeat se incrementa desde capture.c y display.c (codigo C
// que corre en core 1); por eso lo exponemos con linkage C.
extern "C" {
  volatile uint32_t g_core1_heartbeat = 0;
}
static volatile uint32_t g_core0_heartbeat = 0;

static uint32_t g_core1_last_seen   = 0;
static uint32_t g_core1_progress_ms = 0;
static uint32_t g_core0_last_seen   = 0;
static uint32_t g_core0_progress_ms = 0;
static repeating_timer_t g_wd_timer;

static const uint32_t WATCHDOG_TIMEOUT_MS = 8000;
static const uint32_t WATCHDOG_STALE_MS   = 5000;

// LED backend: Pico estandar tiene LED simple en GP25; RP2040-Zero trae un
// WS2812 (NeoPixel) en GP16. La macro USE_NEOPIXEL viene de platformio.ini
// (la define [env:pico_zero]). Encapsulamos init/on/off para que el resto
// del fichero use la misma interfaz en ambos casos.
//
// En la version NeoPixel implementamos un bit-bang WS2812 propio.
// Adafruit_NeoPixel para RP2040 usa PIO + claim_free_sm, lo que choca
// con capture.c (que tambien usa PIO0 y PIO1 con acceso directo a
// registros, sin pasar por la API claim del SDK). El driver bit-bang
// solo toca GPIO y sale del problema entero.
#ifdef USE_NEOPIXEL
  static const int      LED_PIN       = 16;
  static const uint32_t LED_PIN_MASK  = 1u << 16;
  static const uint8_t  LED_BRIGHTNESS = 32;   // 0..255, ~12%
#else
  static const int      LED_PIN  = 25;
#endif

// Colores (24-bit RGB). En la version GP25 los ignoramos (LED es on/off).
static const uint32_t COLOR_BOOT     = 0x0000ff; // azul
static const uint32_t COLOR_CAPTURE  = 0x00ff00; // verde
static const uint32_t COLOR_PAUSED   = 0xffaa00; // ambar

#ifdef USE_NEOPIXEL
// Driver bit-bang para un solo WS2812B. Asume sys_clk = 120 MHz
// (board_build.f_cpu en platformio.ini). Las temporizaciones usan un
// pequeno loop "subs/bne" en vez de bloques largos de nops; asi el
// cuerpo del while se mantiene compacto y los saltos condicionales del
// Cortex-M0+ caben (rango +-256 bytes).
//
// Cada iteracion del loop interno son ~2 ciclos (subs Rd,#1 + bne).
// A 120 MHz, 1 ciclo = 8.33 ns. Target WS2812B (con ~10% de margen):
//   '0': ~0.40 us HIGH, ~0.85 us LOW
//   '1': ~0.80 us HIGH, ~0.45 us LOW

static __attribute__((always_inline)) inline void ws2812_delay(uint32_t iters)
{
  // Cada iter ~ 2 cycles. .syntax unified obliga a GAS a aceptar
  // las formas Thumb-1 estandar (Cortex-M0+) sin convertirlas a T3.
  __asm volatile (
    ".syntax unified        \n"
    "1: subs %[c], %[c], #1 \n"
    "   bne  1b             \n"
    : [c] "+r" (iters)
    :
    : "cc"
  );
}

static void __not_in_flash_func(ws2812_send)(uint32_t rgb)
{
  // Brillo: escala cada componente. Formato de entrada 0x00RRGGBB.
  uint32_t r = ((rgb >> 16) & 0xff) * LED_BRIGHTNESS / 255;
  uint32_t g = ((rgb >>  8) & 0xff) * LED_BRIGHTNESS / 255;
  uint32_t b = ( rgb        & 0xff) * LED_BRIGHTNESS / 255;
  // WS2812B espera GRB, MSB primero.
  uint32_t grb  = (g << 16) | (r << 8) | b;
  uint32_t mask = 0x800000u;

  // Solo bloquea interrupciones del core actual. Core 1 (capture)
  // sigue corriendo sin notarlo.
  uint32_t irq_state = save_and_disable_interrupts();

  while (mask)
  {
    if (grb & mask)
    {
      sio_hw->gpio_set = LED_PIN_MASK;
      ws2812_delay(40);   // ~80 ciclos HIGH  (T1H ~0.67 us)
      sio_hw->gpio_clr = LED_PIN_MASK;
      ws2812_delay(20);   // ~40 ciclos LOW   (T1L ~0.33 us)
    }
    else
    {
      sio_hw->gpio_set = LED_PIN_MASK;
      ws2812_delay(15);   // ~30 ciclos HIGH  (T0H ~0.25 us)
      sio_hw->gpio_clr = LED_PIN_MASK;
      ws2812_delay(45);   // ~90 ciclos LOW   (T0L ~0.75 us)
    }
    mask >>= 1;
  }

  restore_interrupts(irq_state);

  // Latch >50 us en LOW antes del siguiente frame.
  busy_wait_us(60);
}
#endif // USE_NEOPIXEL

static inline void led_init(void)
{
#ifdef USE_NEOPIXEL
  pinMode(LED_PIN, OUTPUT);
  gpio_put(LED_PIN, 0);
  ws2812_send(0); // apaga el pixel
#else
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
#endif
}

static inline void led_on(uint32_t color)
{
#ifdef USE_NEOPIXEL
  ws2812_send(color);
#else
  (void)color;
  digitalWrite(LED_PIN, HIGH);
#endif
}

static inline void led_off(void)
{
#ifdef USE_NEOPIXEL
  ws2812_send(0);
#else
  digitalWrite(LED_PIN, LOW);
#endif
}

static const uint32_t HEARTBEAT_MS   = 500;
// Cada AUTOPOKE_MS reinyectamos 's' a capture.c. Si esta capturando, el
// byte se descarta. Si acaba de hacer dump y volvio a idle, este 's'
// dispara el siguiente ciclo. Asi la captura es continua sin que el
// usuario tenga que pulsar nada.
static const uint32_t AUTOPOKE_MS    = 250;
static volatile bool  g_capturing    = false;
static uint32_t       g_last_toggle  = 0;
static uint32_t       g_last_autopoke = 0;
static bool           g_led_state    = false;

extern "C" {
  // display.c (capture, core 1) y main.cpp (core 0) escriben al mismo
  // UART. El mutex serializa cualquier acceso para que las cadenas no
  // se intercalen byte a byte.
  void sniffer_write(const char *s, int n)
  {
    if (n <= 0 || s == nullptr) return;
    mutex_enter_blocking(&g_uart_mutex);
    Serial1.write(reinterpret_cast<const uint8_t *>(s), (size_t)n);
    mutex_exit(&g_uart_mutex);
  }
}

// Sin banner: el UART debe quedar como un stream limpio de bytes del
// ticket. Por la misma razon el eco de los comandos esta suprimido
// mientras se captura (ver loop()). Para verificar que el firmware
// esta vivo:
//   - 5 destellos del LED al boot (en setup() abajo).
//   - LED parpadeando 1 Hz durante la captura, ambar solido en pausa.
//   - Pulsando 'p' y luego 'h' por UART se obtiene el menu de capture.c.
//
// Lo unico que capture.c puede inyectar en el stream por su cuenta es
// "Synchronization error..." (capture.c::process_buffer), que aparece si
// el ajuste de velocidad no corresponde al bus. Es codigo upstream y no
// se toca; si molesta en post, filtrar esa linea.

// Callback del timer hardware. Corre en ISR de core 0 (no compite con
// core 1). Solo hace lecturas atomicas de los heartbeats y, si ambos
// cores siguen vivos, alimenta el watchdog. Si alguno lleva >5 s sin
// progreso, el watchdog deja de comer y resetea a los 8 s.
static bool watchdog_tick_cb(repeating_timer_t *t)
{
  (void)t;
  uint32_t now = millis();
  uint32_t c1  = g_core1_heartbeat;
  uint32_t c0  = g_core0_heartbeat;

  if (c1 != g_core1_last_seen) { g_core1_last_seen = c1; g_core1_progress_ms = now; }
  if (c0 != g_core0_last_seen) { g_core0_last_seen = c0; g_core0_progress_ms = now; }

  if ((now - g_core1_progress_ms < WATCHDOG_STALE_MS) &&
      (now - g_core0_progress_ms < WATCHDOG_STALE_MS))
  {
    watchdog_update();
  }

  return true;
}

void setup()
{
  // Senal visual de boot: si esto no se ve, ni siquiera setup() arranca.
  led_init();
  for (int i = 0; i < 5; i++)
  {
    led_on(COLOR_BOOT); delay(100);
    led_off();          delay(100);
  }

  mutex_init(&g_uart_mutex);

  // sys_clk = 120 MHz se fija via board_build.f_cpu en platformio.ini,
  // antes de que arranque cualquier periferico.

  Serial1.begin(115200);

  // Si el reset anterior lo causo el watchdog, deja constancia en el
  // stream una sola vez. Es facil de filtrar en post si molesta.
  if (watchdog_caused_reboot())
    sniffer_write("# watchdog reset\r\n", 18);

  // CRITICO. El core arduino-pico se apropia de la FIFO inter-core, que
  // es justo el canal que capture.c usa para arrancar core 1 y para
  // recibir comandos. Cadena exacta (cores/rp2040):
  //
  //   main.cpp:171        rp2040.fifo.registerCore()  <- ANTES de setup()
  //   RP2040Support.h:180   irq_set_exclusive_handler(SIO_IRQ_PROC0, _irq)
  //   RP2040Support.h:181   irq_set_enabled(SIO_IRQ_PROC0, true)
  //   RP2040Support.h:256   _irq: while (multicore_fifo_rvalid()) pop()
  //
  // Ese _irq descarta todo lo que no sea su token _GOTOSLEEP. Con el
  // activo se come el eco que el bootrom de core 1 devuelve por cada
  // palabra del handshake, y capture.c::core1_start() queda colgado para
  // siempre en su "while (0 == (SIO->FIFO_ST & VLD_Msk));".
  //
  // Lo desactivamos (el handler sigue registrado, solo deshabilitado en
  // el NVIC de core 0) y drenamos lo que hubiera quedado. El orden
  // importa: primero deshabilitar, luego drenar.
  //
  // Consecuencia a respetar: este firmware NO puede definir setup1() ni
  // loop1(). Si existieran, el core lanzaria core 1 por su cuenta con
  // multicore_launch_core1() y chocaria de frente con core1_start().
  // Tampoco usar EEPROM.commit() ni LittleFS: escriben en flash via
  // idleOtherCore(), que empuja _GOTOSLEEP por esta FIFO y espera un ACK
  // que core 1 (corriendo core1_main(), sin este IRQ) nunca dara.
  irq_set_enabled(SIO_IRQ_PROC0, false);
  while (sio_hw->fifo_st & SIO_FIFO_ST_VLD_BITS)
    (void)sio_hw->fifo_rd;

  capture_init();

  // Auto-arranque: empuja la primera 's'. Desde aqui loop() la
  // reinyectara cada AUTOPOKE_MS mientras g_capturing siga true.
  capture_command('s');
  g_capturing = true;
  g_last_autopoke = millis();

  // Watchdog: arranca el timer que vigila los heartbeats y habilita
  // el watchdog hardware. Si el timer cb deja de alimentarlo durante
  // WATCHDOG_TIMEOUT_MS, el chip se resetea. pause_on_debug=true para
  // no interferir si alguien engancha un debugger.
  uint32_t now = millis();
  g_core0_progress_ms = now;
  g_core1_progress_ms = now;
  add_repeating_timer_ms(-200, watchdog_tick_cb, NULL, &g_wd_timer);
  watchdog_enable(WATCHDOG_TIMEOUT_MS, true);
}

void loop()
{
  g_core0_heartbeat++;
  uint32_t now = millis();

  // Modo continuo: si g_capturing esta activo y han pasado AUTOPOKE_MS,
  // reinyectamos 's'. Si capture.c esta a media captura el byte se
  // descarta; si acaba de volcar y volvio a idle, reanuda ciclo.
  if (g_capturing && (now - g_last_autopoke >= AUTOPOKE_MS))
  {
    g_last_autopoke = now;
    capture_command('s');
  }

  if (Serial1.available())
  {
    int c = Serial1.read();

    // Eco local SOLO en pausa. Mientras g_capturing esta activo el UART
    // tiene que ser un stream puro de bytes del ticket: un caracter de
    // eco se incrustaria en mitad del payload ESC/POS y corromperia el
    // volcado. En pausa si interesa el eco, porque ahi es cuando se
    // reconfigura con 'h', 'e', 'g', 'l'... y las terminales UART no
    // hacen eco local por su cuenta.
    //
    // Se evalua ANTES de actualizar g_capturing: la 'p' que pausa no se
    // ve (la senal de que entro es el LED en ambar solido), y la 's' que
    // reanuda si se ve porque se teclea estando aun en pausa.
    if (!g_capturing)
    {
      char ch = (char)c;
      sniffer_write(&ch, 1);
      if (ch == '\r') sniffer_write("\n", 1);
    }

    if      (c == 's') { g_capturing = true;  g_last_autopoke = now; }
    else if (c == 'p') { g_capturing = false; }

    capture_command(c);
  }

  // LED:
  //   - parpadeando 1 Hz en verde mientras g_capturing -> operacion normal.
  //   - solido ambar cuando g_capturing == false -> pausado.
  // (En el Pico estandar, "verde" y "ambar" se reducen a on/off; el color
  //  solo lo distingue el NeoPixel de la RP2040-Zero.)
  if (g_capturing)
  {
    if (now - g_last_toggle >= HEARTBEAT_MS)
    {
      g_last_toggle = now;
      g_led_state = !g_led_state;
      if (g_led_state) led_on(COLOR_CAPTURE);
      else             led_off();
    }
  }
  else
  {
    if (!g_led_state)
    {
      g_led_state = true;
      led_on(COLOR_PAUSED);
    }
  }
}
