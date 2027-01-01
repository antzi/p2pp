#include "p2pp/net_addr.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>

static int parse_port_digits(const char *s, uint16_t *port_out)
{
    if (!s || !*s)
        return -1;
    unsigned long value = 0;
    for (const char *p = s; *p; ++p) {
        if (!isdigit((unsigned char)*p))
            return -1;
        value = value * 10UL + (unsigned long)(*p - '0');
        if (value > 65535UL)
            return -1;
    }
    if (value == 0)
        return -1;
    *port_out = (uint16_t)value;
    return 0;
}

int p2pp_parse_host_port(const char *text,
                         char *host_out, size_t host_len,
                         uint16_t *port_out)
{
    if (!text || !host_out || host_len == 0 || !port_out)
        return -1;

    char trimmed[512];
    while (*text == ' ' || *text == '\t')
        ++text;
    size_t len = strlen(text);
    while (len > 0 && (text[len - 1] == ' ' || text[len - 1] == '\t'))
        --len;
    if (len == 0 || len >= sizeof(trimmed))
        return -1;
    memcpy(trimmed, text, len);
    trimmed[len] = '\0';

    const char *host_start = trimmed;
    size_t host_size = 0;
    const char *port_start = NULL;

    if (trimmed[0] == '[') {
        char *close = strchr(trimmed, ']');
        if (!close)
            return -1;
        if (close[1] != ':')
            return -1;
        host_start = trimmed + 1;
        host_size = (size_t)(close - host_start);
        port_start = close + 2;
    } else {
        char *colon = strchr(trimmed, ':');
        if (!colon)
            return -1;
        /* More than one colon without brackets is an ambiguous IPv6 literal. */
        if (strchr(colon + 1, ':'))
            return -1;
        host_size = (size_t)(colon - trimmed);
        port_start = colon + 1;
    }

    if (host_size == 0 || host_size >= host_len)
        return -1;
    memcpy(host_out, host_start, host_size);
    host_out[host_size] = '\0';

    uint16_t port = 0;
    if (parse_port_digits(port_start, &port) != 0)
        return -1;
    *port_out = port;
    return 0;
}

int p2pp_format_host_port(const char *host, uint16_t port,
                          char *out, size_t out_len)
{
    if (!host || !host[0] || !out || out_len == 0)
        return -1;
    int n;
    if (strchr(host, ':'))
        n = snprintf(out, out_len, "[%s]:%u", host, (unsigned)port);
    else
        n = snprintf(out, out_len, "%s:%u", host, (unsigned)port);
    if (n < 0 || (size_t)n >= out_len)
        return -1;
    return 0;
}

int p2pp_parse_ip(const char *host, uint8_t out[16], int *out_len)
{
    if (!host || !out || !out_len)
        return -1;

    char buf[128];
    size_t len = strlen(host);
    if (len >= sizeof(buf))
        return -1;
    memcpy(buf, host, len + 1);
    if (len >= 2 && buf[0] == '[' && buf[len - 1] == ']') {
        memmove(buf, buf + 1, len - 2);
        buf[len - 2] = '\0';
    }

    struct in_addr v4;
    if (inet_pton(AF_INET, buf, &v4) == 1) {
        memcpy(out, &v4, 4);
        *out_len = 4;
        return 0;
    }
    struct in6_addr v6;
    if (inet_pton(AF_INET6, buf, &v6) == 1) {
        memcpy(out, &v6, 16);
        *out_len = 16;
        return 0;
    }
    return -1;
}

int p2pp_format_ip(const uint8_t *ip, int ip_len,
                   char *out, size_t out_len)
{
    if (!ip || !out || out_len == 0)
        return -1;
    if (ip_len == 4) {
        if (!inet_ntop(AF_INET, ip, out, (socklen_t)out_len))
            return -1;
        return 0;
    }
    if (ip_len == 16) {
        if (!inet_ntop(AF_INET6, ip, out, (socklen_t)out_len))
            return -1;
        return 0;
    }
    return -1;
}
