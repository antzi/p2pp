#ifndef P2PP_NET_ADDR_H
#define P2PP_NET_ADDR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Parse a "host:port" endpoint.  IPv6 literals must be bracketed, e.g.
   "[2001:db8::1]:6881".  host_out receives the host without brackets.
   Returns 0 on success, -1 on malformed input. */
int p2pp_parse_host_port(const char *text,
                         char *host_out, size_t host_len,
                         uint16_t *port_out);

/* Format a host and port, bracketing IPv6 literals. */
int p2pp_format_host_port(const char *host, uint16_t port,
                          char *out, size_t out_len);

/* Parse an IPv4 or IPv6 literal (optional surrounding brackets are
   accepted).  out must have room for 16 bytes; out_len is 4 or 16. */
int p2pp_parse_ip(const char *host, uint8_t out[16], int *out_len);

/* Format a 4-byte IPv4 or 16-byte IPv6 address (without brackets). */
int p2pp_format_ip(const uint8_t *ip, int ip_len,
                   char *out, size_t out_len);

#ifdef __cplusplus
}
#endif

#endif
