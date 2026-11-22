/* What Music+'s network code (netfiles.c, netsmb.c, lanpage.c, download.c)
 * needs from AuroraOS. The C SDK's runtime links the OS's own network code
 * (src/os/AppNet.c, WiFiTcp.c, Timer9.c) into every app, but the SDK does not
 * publish these calls, so they are declared here as the OS declares them
 * (include/appnet.h, include/wifi.h, include/timer.h). Music+ drives the core's
 * two TCP channels itself: channel 0 to the places, channel 1 for the Add over
 * LAN page, which the SDK's sockets cannot do (no listen()). */
#ifndef MUSICPLUS_OSNET_H
#define MUSICPLUS_OSNET_H

#include <stdint.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

/* AppNet.c */
int appnet_ready(void);
int appnet_online(void);
u32 appnet_ip(void);
int appnet_resolve(const char *host, u32 *ip);
int appnet_tcp_open(u32 ip, u32 port, u32 timeout_ms); /* channel 0 */
int appnet_tcp_listen_channel(u32 channel, u32 port);
void appnet_tcp_release(void);                          /* channel 0 */
void appnet_tcp_release_channel(u32 channel);
const char *appnet_error(void);

/* WiFiTcp.c: the selected channel's rings. */
enum { WIFI_TCP_IDLE = 0, WIFI_TCP_CONNECTING, WIFI_TCP_OPEN, WIFI_TCP_CLOSED };
enum { WIFI_TCP_KEEP = 0, WIFI_TCP_FIN, WIFI_TCP_ABORT };
void wifi_tcp_select(uint32_t channel);
uint32_t wifi_tcp_state(void);
uint32_t wifi_tcp_write(const void *p, uint32_t n);
uint32_t wifi_tcp_read(void *p, uint32_t n);
uint32_t wifi_tcp_rx_ready(void);
uint32_t wifi_tcp_tx_room(void);
void wifi_tcp_close(uint32_t how);
void wifi_tcp_alive(void);

/* AppNet.c and WiFiUdp.c: one UDP port, in the background (disco.c). */
int appnet_udp_bind(u32 port);
void appnet_udp_unbind(void);
uint32_t wifi_udp_state(void);
int wifi_udp_send(uint32_t ip, uint32_t port, const void *p, uint32_t n);
int wifi_udp_recv(void *p, uint32_t max, uint32_t *ip, uint32_t *port, int take);
void wifi_udp_alive(void);

/* Timer9.c */
uint32_t timer_ticks(void);
uint32_t timer_us_since(uint32_t t0);

/* The OS's update button draws while a network call waits; nothing does in
 * Music+ (port.c). */
extern void (*updater_wait_hook)(u32 ms);

/* The file requests netfiles.c answers, as the plugin API numbers them
 * (include/aurora_plugin.h). */
enum {
  AURORA_FILE_LIST = 1,
  AURORA_FILE_READ = 2,
  AURORA_FILE_SIZE = 3,
  AURORA_FILE_WRITE = 4,
  AURORA_FILE_DELETE = 5,
};
#define AURORA_FILE_DIR 1u
enum {
  AURORA_FILE_PENDING = -1,
  AURORA_FILE_OK = 0,
  AURORA_FILE_NOT_FOUND = 1,
  AURORA_FILE_ERROR = 2,
  AURORA_FILE_DENIED = 3,
  AURORA_FILE_GONE = 4,
};

/* A path on the SD card as the app opens it (port.c: the same path; the PC
 * tests put the card in a folder). */
const char *mp_sd(const char *path);
/* Makes every folder on the way to `path`'s last name. */
void mp_mkdirs(const char *path);

#endif
