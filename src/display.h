#ifndef _DISPLAY_H_
#define _DISPLAY_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void display_putc(char c);
void display_puts(const char *s);
void display_puthex(uint32_t v, int size);
void display_putdec(uint32_t v, int size);
void display_buffer(void);

#ifdef __cplusplus
}
#endif

#endif // _DISPLAY_H_
