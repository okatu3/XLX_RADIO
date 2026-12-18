#pragma once
/* After a crash: the reset reason and the crash summary kept in the "coredump" flash partition. */
typedef void (*crash_puts_fn)(const char *text);
void crashinfo_boot(void);                   /* logs the reset reason, and the crash if the last reset was one */
void crashinfo_print(crash_puts_fn puts);    /* console 'crash' */
void crashinfo_clear(void);
