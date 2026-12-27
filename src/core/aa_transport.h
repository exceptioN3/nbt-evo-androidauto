/* Transport layer API for NBT EVO Android Auto:
 *   - QNX 6.5.0 io-usb (libusbdi.so.2) AOA host (auto-probing OMAP & Jacinto qnet)
 *   - TCP transport (Wireless AA port 5277 / ADB forward / host testing)
 */
#ifndef EVO_AA_TRANSPORT_H
#define EVO_AA_TRANSPORT_H

#include "aa_core.h"

/* QNX io-usb AOA transport (auto-probes custom_path, /dev/io-usb/io-usb,
 * /net/hu-jacinto/dev/io-usb/io-usb, /dev/io-usb-dcd/io-usb). */
int  evo_usb_open(const char *custom_path, aa_log_fn lg, aa_status_fn st,
                  int wait_s, volatile int *stop_flag, aa_transport_t *t,
                  char *desc_out, size_t desc_cap);
void evo_usb_close(void);

/* TCP transport:
 *   host != NULL -> connect to host:port (e.g. ADB forward / phone hotspot)
 *   host == NULL -> listen on port (e.g. 5277 for Wireless AA phone connect) */
int  evo_tcp_open(const char *host, int port, aa_log_fn lg, aa_status_fn st,
                  int wait_s, volatile int *stop_flag, aa_transport_t *t,
                  char *desc_out, size_t desc_cap);
void evo_tcp_close(void);

#endif /* EVO_AA_TRANSPORT_H */
