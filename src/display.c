// Filtro de payload ESC/POS sobre el buffer capturado.
//
// El sniffer corre en modo continuo (main.cpp reinyecta 's'). Cada ciclo
// captura hasta llenar g_buffer, y al terminar capture.c llama a
// display_buffer(). Aqui ya no formateamos un dump tipo Wireshark: lo
// que hacemos es recorrer el buffer, detectar las transacciones
// host -> impresora (OUT a un endpoint bulk != 0) y emitir por UART
// SOLO los bytes de payload de cada DATA0/DATA1.
//
// Resultado: el UART queda como un stream limpio de los bytes que el
// host manda a la impresora. Comandos ESC/POS y texto imprimible mezclados,
// nada de SOFs, control transfers, IN responses, NAK, ni metadatos.
//
// Sobre retransmisiones: emitimos al ver DATAx sin esperar al ACK. Si
// la impresora hace NAK y el host reintenta, veras el mismo bloque
// duplicado. Es preferible duplicar visiblemente (facil de limpiar en
// post) a perder bytes silenciosamente cuando un ACK cae en una ventana
// de dump entre ciclos.
//
// Las funciones display_putc/puts/puthex/putdec se mantienen porque
// capture.c::print_help() y change_setting() las usan al pulsar 'h',
// 'e', 'g', etc. desde la UART -- siguen siendo utiles para reconfig
// en campo.

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "display.h"
#include "capture.h"
#include "globals.h"

extern void sniffer_write(const char *s, int n);

// Heartbeat para el watchdog (definido en main.cpp). A 115200 baud son
// ~11.5 KB/s, asi que emitir un ciclo con decenas de KB de payload tarda
// varios segundos; sin bumpear esto, el watchdog nos resetearia en mitad
// de la emision.
extern volatile uint32_t g_core1_heartbeat;

//-- helpers de formateo (necesarios para print_help en capture.c) ----------

static void format_hex(char *buf, uint32_t v, int size)
{
  static const char hex[] = "0123456789abcdef";
  if (size <= 0) size = 1;
  if (size > 8)  size = 8;
  for (int i = size - 1; i >= 0; i--)
    *buf++ = hex[(v >> (i * 4)) & 0xf];
  *buf = 0;
}

static void format_dec(char *buf, uint32_t v, int size)
{
  char tmp[11];
  int  n = 0;

  if (v == 0)
  {
    tmp[n++] = '0';
  }
  else
  {
    while (v && n < (int)sizeof(tmp))
    {
      tmp[n++] = '0' + (v % 10);
      v /= 10;
    }
  }

  while (n < size && size <= (int)sizeof(tmp))
  {
    *buf++ = ' ';
    size--;
  }

  while (n--) *buf++ = tmp[n];
  *buf = 0;
}

void display_putc(char c)
{
  sniffer_write(&c, 1);
}

void display_puts(const char *s)
{
  if (!s) return;
  sniffer_write(s, (int)strlen(s));
}

void display_puthex(uint32_t v, int size)
{
  char buf[12];
  format_hex(buf, v, size);
  sniffer_write(buf, (int)strlen(buf));
}

void display_putdec(uint32_t v, int size)
{
  char buf[16];
  format_dec(buf, v, size);
  sniffer_write(buf, (int)strlen(buf));
}

//-- filtro de payload ------------------------------------------------------
//
// Estado persistente entre ciclos de captura. Cuando un ciclo termina y
// arranca el siguiente, conservamos donde estabamos en la maquina de
// estados USB -- los static aqui sobreviven a las llamadas sucesivas a
// display_buffer().

typedef enum {
  EXP_NONE,   // entre transacciones / esperando un nuevo token
  EXP_DATA,   // vi OUT a ep!=0; espero el DATAx
  EXP_ACK,    // emitido el DATA; espero ACK o NAK para volver a NONE/DATA
} filter_state_t;

static filter_state_t s_state = EXP_NONE;

void display_buffer(void)
{
  if (g_buffer_info.count == 0)
    return;

  int rd_ptr = 0;

  for (int i = 0; i < g_buffer_info.count; i++)
  {
    g_core1_heartbeat++;

    uint32_t flags   = g_buffer[rd_ptr];
    int      size    = flags & CAPTURE_SIZE_MASK;
    uint8_t *payload = (uint8_t *)&g_buffer[rd_ptr + 2];
    int      pid     = payload[1] & 0x0f;

    rd_ptr += (((size + 3) / 4) + 2);

    // RESETs, LS SOFs y errores rompen cualquier transaccion en curso.
    if (flags & (CAPTURE_RESET | CAPTURE_LS_SOF | CAPTURE_ERROR_MASK))
    {
      s_state = EXP_NONE;
      continue;
    }

    // SOFs no llevan datos, los saltamos sin tocar estado.
    if (pid == Pid_Sof)
      continue;

    switch (pid)
    {
      case Pid_Out:
      {
        // Token OUT: extraer endpoint. ep == 0 es control transfer
        // (enumeracion, etc.) y NO nos interesa. ep != 0 es bulk hacia
        // la impresora.
        int v  = (payload[3] << 8) | payload[2];
        int ep = (v >> 7) & 0xf;
        s_state = (ep != 0) ? EXP_DATA : EXP_NONE;
        break;
      }

      case Pid_Data0:
      case Pid_Data1:
      {
        if (s_state != EXP_DATA)
        {
          s_state = EXP_NONE;
          break;
        }
        // size = SYNC(1) + PID(1) + payload(N) + CRC16(2) => payload = size-4
        int payload_len = size - 4;
        if (payload_len > 0 && payload_len <= 1024)
        {
          // Emite payload tal cual, byte a byte, sin formato.
          sniffer_write((const char *)&payload[2], payload_len);
        }
        s_state = EXP_ACK;
        break;
      }

      case Pid_Ack:
      case Pid_Nak:
        // Cerramos la transaccion en cualquiera de los dos casos.
        // (Como emitimos en DATA, no necesitamos diferenciar aqui.)
        s_state = EXP_NONE;
        break;

      // Resto de PIDs (IN, SETUP, PING, SPLIT, PRE/ERR, MDATA, DATA2...)
      // no son tráfico host -> impresora que nos interese.
      default:
        s_state = EXP_NONE;
        break;
    }
  }
}
