#ifndef HOVER_DEBUG_SERVER_H
#define HOVER_DEBUG_SERVER_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Legacy 20 debug slots preserved for backwards compatibility
extern float debug_var[20];

// Start / stop the on-device HTTP Control & Tuning web server (port 80)
void hover_debug_server_start(void);
void hover_debug_server_stop(void);
bool hover_debug_server_is_running(void);

#ifdef __cplusplus
}
#endif

#endif // HOVER_DEBUG_SERVER_H
