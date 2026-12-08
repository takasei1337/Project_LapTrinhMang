#ifndef ROUTER_H
#define ROUTER_H

#include <sqlite3.h>
#include <stddef.h>

/*
 * Module dinh tuyen request va xu ly giao thuc JSON - Tuan Anh
 */

/* Xu ly request JSON tu client va gui response qua socket fd */
void router_process_message(sqlite3 *db, int client_fd, const char *raw_json, size_t json_len);

#endif
