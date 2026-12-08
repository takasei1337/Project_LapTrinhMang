#define _POSIX_C_SOURCE 200809L

#include "tcp_server.h"
#include "protocol.h"
#include "router.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/*
 * Module TCP Server - Tuan Anh
 * Xu ly ket noi socket, non-blocking / poll, dong khung thong diep
 * va xu ly truong hop TCP chia hoac gop message.
 */

/* Cau truc quan ly ket noi cua mot client */
typedef struct {
    int fd;
    unsigned char *buffer;
    size_t len;
    size_t cap;
} client_conn_t;

/* Cau truc server tong the */
struct tcp_server {
    int server_fd;
    int port;
    sqlite3 *db;
    volatile int running;
    client_conn_t clients[MAX_CLIENTS];
};

/* Gui toan bo so byte can thiet qua TCP socket */
static int send_all(int fd, const void *buf, size_t count)
{
    const unsigned char *p = (const unsigned char *)buf;
    while (count > 0) {
        ssize_t sent = send(fd, p, count, 0);
        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (sent == 0) {
            return -1;
        }
        p += sent;
        count -= (size_t)sent;
    }
    return 0;
}

/* Gui message JSON co dong khung 4 byte header theo network byte order */
int tcp_send_response(int client_fd, const char *json_str, size_t json_len)
{
    if (client_fd < 0 || !json_str || json_len == 0 || json_len > MAX_MESSAGE_SIZE) {
        return -1;
    }

    /* Chuyen do dai sang network byte order (big-endian) */
    uint32_t header_be = htonl((uint32_t)json_len);

    /* Gui 4 byte header */
    if (send_all(client_fd, &header_be, MESSAGE_HEADER_SIZE) != 0) {
        return -1;
    }

    /* Gui toan bo noi dung JSON */
    if (send_all(client_fd, json_str, json_len) != 0) {
        return -1;
    }

    return 0;
}

/* Ngat ket noi va giai phong bo dem cua mot client */
static void client_drop(client_conn_t *c)
{
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    if (c->buffer) {
        free(c->buffer);
        c->buffer = NULL;
    }
    c->len = 0;
    c->cap = 0;
}

/* Them du lieu vua nhan duoc vao bo dem dong cua client */
static int client_append(client_conn_t *c, const unsigned char *data, size_t n)
{
    if (n > MAX_MESSAGE_SIZE + MESSAGE_HEADER_SIZE - c->len) {
        return -1; /* Vuot qua kich thuoc message toi da cho phep */
    }

    size_t needed = c->len + n;
    if (needed > c->cap) {
        size_t new_cap = c->cap ? c->cap * 2 : 4096;
        while (new_cap < needed) {
            new_cap *= 2;
        }
        unsigned char *new_buf = realloc(c->buffer, new_cap);
        if (!new_buf) {
            return -1;
        }
        c->buffer = new_buf;
        c->cap = new_cap;
    }

    memcpy(c->buffer + c->len, data, n);
    c->len = needed;
    return 0;
}

/* Xu ly tat ca cac message hoan chinh trong bo dem cua client (TCP framing) */
static int client_consume(tcp_server_t *server, client_conn_t *c)
{
    while (c->len >= MESSAGE_HEADER_SIZE) {
        /* Doc 4 byte header de lay do dai message */
        uint32_t net_len = 0;
        memcpy(&net_len, c->buffer, MESSAGE_HEADER_SIZE);
        size_t msg_len = (size_t)ntohl(net_len);

        /* Kiem tra tinh hop le cua do dai message */
        if (msg_len == 0 || msg_len > MAX_MESSAGE_SIZE) {
            return -1; /* Header sai quy cach, ngat ket noi client */
        }

        /* Neu chua nhan du so byte cua message, doi tiep o lan poll tiep theo */
        if (c->len < MESSAGE_HEADER_SIZE + msg_len) {
            return 0;
        }

        /* Trich xuat payload JSON hoan chinh */
        char *json_payload = malloc(msg_len + 1);
        if (!json_payload) {
            return -1;
        }
        memcpy(json_payload, c->buffer + MESSAGE_HEADER_SIZE, msg_len);
        json_payload[msg_len] = '\0';

        /* Chuyen message sang module router de xu ly */
        router_process_message(server->db, c->fd, json_payload, msg_len);
        free(json_payload);

        /* Dich chuyen cac byte con lai ve dau bo dem */
        size_t total_consumed = MESSAGE_HEADER_SIZE + msg_len;
        size_t remaining = c->len - total_consumed;
        if (remaining > 0) {
            memmove(c->buffer, c->buffer + total_consumed, remaining);
        }
        c->len = remaining;
    }

    return 0;
}

tcp_server_t *tcp_server_create(int port, sqlite3 *db)
{
    if (!db) {
        return NULL;
    }

    tcp_server_t *server = calloc(1, sizeof(tcp_server_t));
    if (!server) {
        return NULL;
    }

    server->port = port;
    server->db = db;
    server->running = 0;

    for (int i = 0; i < MAX_CLIENTS; i++) {
        server->clients[i].fd = -1;
    }

    /* 1. Khoi tao socket TCP IPv4 */
    server->server_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (server->server_fd < 0) {
        perror("Khong the tao socket");
        free(server);
        return NULL;
    }

    /* 2. Cho phep tai su dung cong ngay sau khi server tat */
    int reuse = 1;
    if (setsockopt(server->server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        perror("setsockopt SO_REUSEADDR that bai");
    }

    /* 3. Gan socket voi dia chi va cong */
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(server->server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("Khong the bind socket");
        close(server->server_fd);
        free(server);
        return NULL;
    }

    /* 4. Bat dau lang nghe ket noi */
    if (listen(server->server_fd, 64) < 0) {
        perror("Khong the listen tren socket");
        close(server->server_fd);
        free(server);
        return NULL;
    }

    return server;
}

int tcp_server_run(tcp_server_t *server)
{
    if (!server || server->server_fd < 0) {
        return -1;
    }

    /* Bo qua SIGPIPE de tranh bi tat dot ngot khi client dong ket noi bat ngo */
    signal(SIGPIPE, SIG_IGN);

    server->running = 1;
    printf("TCP Server dang lang nghe tai cong %d...\n", server->port);

    struct pollfd pfds[MAX_CLIENTS + 1];

    while (server->running) {
        /* Chuan bi danh sach pollfd */
        pfds[0].fd = server->server_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;

        for (int i = 0; i < MAX_CLIENTS; i++) {
            pfds[i + 1].fd = server->clients[i].fd;
            pfds[i + 1].events = (server->clients[i].fd >= 0) ? POLLIN : 0;
            pfds[i + 1].revents = 0;
        }

        int poll_rc = poll(pfds, MAX_CLIENTS + 1, 500);
        if (poll_rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("Loi poll");
            break;
        }
        if (poll_rc == 0) {
            continue; /* Timeout, kiem tra lai server->running */
        }

        /* Co ket noi moi den server socket */
        if (pfds[0].revents & POLLIN) {
            struct sockaddr_in client_addr;
            socklen_t addr_len = sizeof(client_addr);
            int new_fd = accept(server->server_fd, (struct sockaddr *)&client_addr, &addr_len);

            if (new_fd >= 0) {
                int slot = -1;
                for (int i = 0; i < MAX_CLIENTS; i++) {
                    if (server->clients[i].fd < 0) {
                        slot = i;
                        break;
                    }
                }

                if (slot >= 0) {
                    server->clients[slot].fd = new_fd;
                    server->clients[slot].len = 0;
                } else {
                    fprintf(stderr, "Dat gioi han toi da %d client, tu choi ket noi moi\n", MAX_CLIENTS);
                    close(new_fd);
                }
            } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                perror("Loi accept");
            }
        }

        /* Xu ly su kien tu cac client */
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (server->clients[i].fd < 0) {
                continue;
            }

            short revents = pfds[i + 1].revents;

            if (revents & (POLLERR | POLLHUP | POLLNVAL)) {
                client_drop(&server->clients[i]);
                continue;
            }

            if (revents & POLLIN) {
                unsigned char temp_buf[8192];
                ssize_t n = recv(server->clients[i].fd, temp_buf, sizeof(temp_buf), 0);

                if (n <= 0) {
                    /* Client dong ket noi hoac xay ra loi doc */
                    client_drop(&server->clients[i]);
                } else {
                    if (client_append(&server->clients[i], temp_buf, (size_t)n) < 0 ||
                        client_consume(server, &server->clients[i]) < 0) {
                        /* Message qua lon hoac header khong hop le -> ngat ket noi */
                        client_drop(&server->clients[i]);
                    }
                }
            }
        }
    }

    return 0;
}

void tcp_server_stop(tcp_server_t *server)
{
    if (server) {
        server->running = 0;
    }
}

void tcp_server_destroy(tcp_server_t *server)
{
    if (!server) {
        return;
    }

    server->running = 0;

    /* Dong toan bo ket noi cua cac client */
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (server->clients[i].fd >= 0) {
            client_drop(&server->clients[i]);
        }
    }

    /* Dong socket server */
    if (server->server_fd >= 0) {
        close(server->server_fd);
        server->server_fd = -1;
    }

    free(server);
}
