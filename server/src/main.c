#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>

#include "protocol.h"
#include "database.h"
#include "network/tcp_server.h"

#define DEFAULT_DB_PATH "database/app.db"

/*
 * Diem khoi dau cua chuong trinh TCP Server - Tuan Anh
 * Quan ly khoi tao ket noi CSDL, khoi tao socket server, bat tin hieu dung
 * va giai phong tai nguyen khi ket thuc.
 */

static tcp_server_t *g_server = NULL;

static void handle_signal(int sig)
{
    (void)sig;
    printf("\nNhan tin hieu dung server, dang dong cac ket noi...\n");
    if (g_server != NULL) {
        tcp_server_stop(g_server);
    }
}

int main(void)
{
    printf("Khoi dong TCP Server...\n");

    /* 1. Dang ky xu ly tin hieu dung SIGINT va SIGTERM */
    struct sigaction sa;
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    /* 2. Mo ket noi co so du lieu SQLite */
    const char *db_path = DEFAULT_DB_PATH;
    sqlite3 *db = database_open(db_path);
    if (!db) {
        fprintf(stderr, "Loi: Khong the mo co so du lieu tai '%s'.\n", db_path);
        fprintf(stderr, "Goi y: Hay chay 'make init-db' truoc khi khoi dong server.\n");
        return EXIT_FAILURE;
    }

    /* 3. Khoi tao TCP server tren cong SERVER_PORT (hoac QUIZ_TCP_PORT) */
    int port = SERVER_PORT;
    const char *env_port = getenv("QUIZ_TCP_PORT");
    if (env_port && *env_port) {
        int p = atoi(env_port);
        if (p > 0 && p <= 65535) {
            port = p;
        }
    }
    g_server = tcp_server_create(port, db);
    if (!g_server) {
        fprintf(stderr, "Loi: Khong the khoi tao TCP server tren cong %d.\n", port);
        database_close(db);
        return EXIT_FAILURE;
    }

    /* 4. Chay vong lap su kien poll() */
    int rc = tcp_server_run(g_server);

    /* 5. Giai phong tai nguyen va dong server an toan */
    tcp_server_destroy(g_server);
    g_server = NULL;

    database_close(db);
    printf("Server da dung va giai phong toan bo tai nguyen thanh cong.\n");

    return (rc == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}