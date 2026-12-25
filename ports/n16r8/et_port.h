#pragma once
#include "airprint.h"
#ifdef __cplusplus
extern "C" {
#endif
int et_dpi(void);
void et_refresh(void);
void et_record(const char *type,int job,int code,int dpi,int pages,long long bytes,int ms);
bool et_http(airprint_http_t *h,const char *method,const char *path);
bool et_active(void);
bool et_maintenance(void);
void et_init(const char *host);
bool et_poll(int key);
#ifdef __cplusplus
}
#endif
