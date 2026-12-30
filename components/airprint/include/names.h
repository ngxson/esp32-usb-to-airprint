// Answers lookups of the device's plain host name ("http://espairprint/"),
// for computers on which <host>.local (mDNS) does not work: Windows asks
// for a single-label name over LLMNR (UDP 5355, multicast 224.0.0.252) and
// NetBIOS name service (UDP 137, broadcast). IPv4 only; each answer carries
// the address of the interface the question came in on.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stdint.h>

// get_host: the host name now (without ".local"; may change). NetBIOS only
// answers for names up to 15 characters.
// get_ip: our IPv4 address (network order), false when there is none; NULL:
// the source address a socket connected to the asker gets (not on lwIP: a
// connected UDP socket's getsockname() is 0.0.0.0 there, so the board's
// first build with this answered nothing, 2026-12-30).
// Ports 0: the standard ones. One thread and two sockets. 0 = started.
int names_start(const char *(*get_host)(void *ctx), bool (*get_ip)(void *ctx, uint8_t ip[4]), void *ctx,
                int nbns_port, int llmnr_port);

#ifdef __cplusplus
}
#endif
