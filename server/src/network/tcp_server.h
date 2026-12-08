#ifndef TCP_SERVER_H
#define TCP_SERVER_H

#include <sqlite3.h>
#include <stddef.h>

/* So luong client toi da ket noi dong thoi */
#define MAX_CLIENTS 128

typedef struct tcp_server tcp_server_t;

/* Khoi tao server socket tren cong port va gan database */
tcp_server_t *tcp_server_create(int port, sqlite3 *db);

/* Chay vong lap su kien poll() cho den khi co tin hieu dung */
int tcp_server_run(tcp_server_t *server);

/* Yeu cau server dung vong lap */
void tcp_server_stop(tcp_server_t *server);

/* Giai phong toan bo tai nguyen cua server */
void tcp_server_destroy(tcp_server_t *server);

/* Gui response JSON co header do dai 4 byte big-endian */
int tcp_send_response(int client_fd, const char *json_str, size_t json_len);

#endif
