#pragma once

#include "airprint.h"

void webdav_init(const char *url, const char *user, const char *password, const char *folder, const char *automatic);
bool webdav_http(airprint_http_t *h, const char *method, const char *path);
void webdav_kept(const char *id, const uint8_t *jpeg, size_t len);
bool webdav_busy(void);
