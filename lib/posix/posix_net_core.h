#ifndef MICROS_LIB_POSIX_NET_CORE_H
#define MICROS_LIB_POSIX_NET_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

uint16_t micros_posix_bswap16(uint16_t v);
uint32_t micros_posix_bswap32(uint32_t v);

bool micros_posix_inet_pton4(const char *src, uint8_t dst[4]);
bool micros_posix_inet_pton6(const char *src, uint8_t dst[16]);
bool micros_posix_inet_ntop4(const uint8_t src[4], char *dst, size_t size);
bool micros_posix_inet_ntop6(const uint8_t src[16], char *dst, size_t size);

bool micros_posix_parse_port_service(
    const char *serv,
    const char *proto,
    bool numeric_only,
    uint16_t *port_host_out
);
const char *micros_posix_service_name_for_port(uint16_t port_host, bool dgram);
const char *micros_posix_proto_name_for_num(int proto);
int micros_posix_proto_num_for_name(const char *name);
bool micros_posix_proto_entry_at(size_t index, const char **name_out, int *proto_out);
bool micros_posix_service_entry_at(
    size_t index,
    const char **name_out,
    uint16_t *port_host_out,
    const char **proto_out
);
const char *micros_posix_gai_strerror_text(int ecode);

#endif
