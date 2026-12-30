// AirPrint on the ESP32: connects the portable server (components/airprint)
// to the USB printer and announces it with mDNS / DNS-SD.
#pragma once

#include <stdbool.h>

#include "esp_err.h"

// on_job_state(true/false) when an AirPrint job starts/stops (LED).
// The host name to use (<host>.local): `fallback` until a name was set from
// the web UI, then that name as a host name ("ESPAirPrint" -> espairprint).
// Reads the saved name on the first call; valid before airprint_esp_start,
// which calls it with its own hostname otherwise.
const char *airprint_esp_hostname(const char *fallback);
esp_err_t airprint_esp_start(const char *hostname, void (*on_job_state)(bool printing));
// print_job_driver() changed (a printer of another model was plugged in):
// IPP, eSCL and mDNS now name that model. Nothing before airprint_esp_start.
void airprint_esp_driver_changed(void);
