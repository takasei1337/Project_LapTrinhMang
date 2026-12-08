#define _POSIX_C_SOURCE 200809L

#include "router.h"
#include "protocol.h"
#include "room.h"
#include "exam.h"
#include "auth.h"
#include "practice.h"
#include "question.h"
#include "classification.h"
#include "question_classification.h"
#include "session.h"
#include "rbac.h"
#include "logger.h"
#include "tcp_server.h"

#include <arpa/inet.h>
#include <cjson/cJSON.h>
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/*
 * Module Router - Tuan Anh
 * Dinh tuyen cac yeu cau tu client den dung module nghiep vu
 * va dong goi response JSON theo chuan docs/protocol.md.
 */

/* Kiem tra loai request co nam trong danh sach hop le khong */
static int is_admin_or_room_owner(sqlite3 *db, int user_id, int room_id)
{
    sqlite3_stmt *st = NULL;
    int allowed = 0;
    if (sqlite3_prepare_v2(db,
            "SELECT 1 FROM users WHERE id = ?1 AND role = 'ADMIN' "
            "UNION ALL "
            "SELECT 1 FROM rooms WHERE id = ?2 AND owner_id = ?1 LIMIT 1;",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, user_id);
        sqlite3_bind_int(st, 2, room_id);
        if (sqlite3_step(st) == SQLITE_ROW) {
            allowed = 1;
        }
        sqlite3_finalize(st);
    }
    return allowed;
}

static int is_known_request(const char *type)
{
    if (!type) return 0;
    const char *known[] = {
        REQ_AUTH_REGISTER, REQ_AUTH_LOGIN, REQ_AUTH_LOGOUT, REQ_AUTH_PROFILE, REQ_AUTH_UPDATE,
        REQ_PRACTICE_START, REQ_PRACTICE_SUBMIT,
        REQ_QUESTION_LIST, REQ_QUESTION_CREATE, REQ_QUESTION_DETAIL, REQ_QUESTION_UPDATE, REQ_QUESTION_DELETE,
        REQ_SUBJECT_CREATE, REQ_SUBJECT_LIST, REQ_SUBJECT_GET, REQ_SUBJECT_UPDATE, REQ_SUBJECT_DELETE,
        REQ_CHAPTER_CREATE, REQ_CHAPTER_LIST, REQ_CHAPTER_GET, REQ_CHAPTER_UPDATE, REQ_CHAPTER_DELETE,
        REQ_LESSON_CREATE, REQ_LESSON_LIST, REQ_LESSON_GET, REQ_LESSON_UPDATE, REQ_LESSON_DELETE,
        REQ_TOPIC_CREATE, REQ_TOPIC_LIST, REQ_TOPIC_GET, REQ_TOPIC_UPDATE, REQ_TOPIC_DELETE,
        REQ_QCLASS_ASSIGN, REQ_QCLASS_UNASSIGN, REQ_QCLASS_GET, REQ_QCLASS_LIST, REQ_QCLASS_UNASSIGNED,
        REQ_LOG_LIST,
        REQ_ROOM_CREATE, REQ_ROOM_LIST, REQ_ROOM_JOIN, REQ_ROOM_START, REQ_ROOM_FINISH, REQ_ROOM_RESULT,
        REQ_EXAM_START, REQ_EXAM_ANSWER, REQ_EXAM_SUBMIT, REQ_EXAM_RESULT, REQ_EXAM_HISTORY, REQ_EXAM_REVIEW
    };
    size_t count = sizeof(known) / sizeof(known[0]);
    for (size_t i = 0; i < count; i++) {
        if (strcmp(type, known[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Ham gui response chuan hoa theo giao thuc */
static void send_protocol_response(int fd, const char *type, const char *request_id,
                                   int success, cJSON *data,
                                   const char *err_code, const char *err_msg)
{
    cJSON *resp = cJSON_CreateObject();
    if (!resp) {
        if (data) cJSON_Delete(data);
        return;
    }

    cJSON_AddStringToObject(resp, "type", type ? type : "ERROR");

    if (request_id) {
        cJSON_AddStringToObject(resp, "request_id", request_id);
    } else {
        cJSON_AddNullToObject(resp, "request_id");
    }

    cJSON_AddBoolToObject(resp, "success", success ? 1 : 0);

    if (success) {
        cJSON_AddItemToObject(resp, "data", data ? data : cJSON_CreateObject());
        cJSON_AddNullToObject(resp, "error");
    } else {
        if (data) cJSON_Delete(data);
        cJSON_AddNullToObject(resp, "data");

        cJSON *err_obj = cJSON_CreateObject();
        cJSON_AddStringToObject(err_obj, "code", err_code ? err_code : "INTERNAL_ERROR");
        cJSON_AddStringToObject(err_obj, "message", err_msg ? err_msg : "Loi he thong");
        cJSON_AddItemToObject(resp, "error", err_obj);
    }

    char *json_str = cJSON_PrintUnformatted(resp);
    cJSON_Delete(resp);

    if (json_str) {
        tcp_send_response(fd, json_str, strlen(json_str));
        free(json_str);
    }
}

/* Tien ich doc so nguyen tu JSON object */
static int get_json_int(cJSON *obj, const char *key, int default_val)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsNumber(item) && item->valuedouble >= INT_MIN &&
        item->valuedouble <= INT_MAX && item->valuedouble == (double)item->valueint) {
        return item->valueint;
    }
    return default_val;
}

static int get_json_integer(cJSON *obj, const char *key, int *out_value)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsNumber(item) || item->valuedouble < INT_MIN ||
        item->valuedouble > INT_MAX || item->valuedouble != (double)item->valueint) {
        return 0;
    }
    *out_value = item->valueint;
    return 1;
}

static const char *get_json_str(cJSON *obj, const char *key)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (cJSON_IsString(item) && item->valuestring) ? item->valuestring : NULL;
}

static const char *map_rbac_err(int auth_rc)
{
    if (auth_rc == RBAC_ERR_UNAUTHORIZED) return "UNAUTHORIZED";
    if (auth_rc == RBAC_ERR_FORBIDDEN) return "FORBIDDEN";
    return "DATABASE_ERROR";
}

static void extract_client_ip(int client_fd, cJSON *req, char *out_ip, size_t cap)
{
    if (!out_ip || cap == 0) return;
    out_ip[0] = '\0';
    cJSON *ip_item = cJSON_GetObjectItemCaseSensitive(req, "client_ip");
    if (cJSON_IsString(ip_item) && ip_item->valuestring && ip_item->valuestring[0] != '\0') {
        snprintf(out_ip, cap, "%s", ip_item->valuestring);
        return;
    }
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    if (client_fd >= 0 && getpeername(client_fd, (struct sockaddr *)&addr, &len) == 0 &&
        addr.sin_family == AF_INET) {
        inet_ntop(AF_INET, &addr.sin_addr, out_ip, (socklen_t)cap);
    }
}

/* Xac thuc phien thong qua module Session dung chung (kem doi chieu IP). */
static int authenticate_session(sqlite3 *db, int client_fd, cJSON *req, int *out_user_id)
{
    cJSON *token = cJSON_GetObjectItemCaseSensitive(req, "session_token");
    if (!cJSON_IsString(token) || !token->valuestring) {
        return SESSION_ERR_INVALID_PARAM;
    }
    char client_ip[64] = {0};
    extract_client_ip(client_fd, req, client_ip, sizeof(client_ip));
    return session_validate_with_ip(db, token->valuestring, client_ip, out_user_id, NULL, 0);
}

static char *create_user_session(sqlite3 *db, int user_id, const char *client_ip)
{
    char *token = NULL;
    if (session_create_with_ip(db, user_id, SESSION_DEFAULT_TTL_SECONDS, client_ip, &token) != SESSION_SUCCESS) {
        return NULL;
    }
    return token;
}

static int revoke_user_session(sqlite3 *db, cJSON *req)
{
    cJSON *token = cJSON_GetObjectItemCaseSensitive(req, "session_token");
    if (!cJSON_IsString(token) || !token->valuestring) return SESSION_ERR_INVALID_PARAM;
    return session_revoke(db, token->valuestring);
}

static const char *request_session_token(cJSON *req)
{
    cJSON *token = cJSON_GetObjectItemCaseSensitive(req, "session_token");
    return cJSON_IsString(token) ? token->valuestring : NULL;
}

/* Tao data cho EXAM_START_RESULT tuattempt_id va room_id */
static cJSON *build_exam_start_data(sqlite3 *db, int attempt_id, int room_id)
{
    sqlite3_stmt *stmt = NULL;
    const char *sql_meta = "SELECT strftime('%Y-%m-%dT%H:%M:%SZ', a.started_at), "
                           "       r.duration_minutes, "
                           "       strftime('%Y-%m-%dT%H:%M:%SZ', a.started_at, '+' || r.duration_minutes || ' minutes') "
                           "FROM exam_attempts a JOIN rooms r ON r.id = a.room_id "
                           "WHERE a.id = ? AND a.room_id = ?;";

    if (sqlite3_prepare_v2(db, sql_meta, -1, &stmt, NULL) != SQLITE_OK) {
        return NULL;
    }

    sqlite3_bind_int(stmt, 1, attempt_id);
    sqlite3_bind_int(stmt, 2, room_id);

    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return NULL;
    }

    const unsigned char *started_at = sqlite3_column_text(stmt, 0);
    int duration_minutes = sqlite3_column_int(stmt, 1);
    const unsigned char *deadline = sqlite3_column_text(stmt, 2);

    cJSON *data = cJSON_CreateObject();
    cJSON_AddNumberToObject(data, "attempt_id", attempt_id);
    cJSON_AddNumberToObject(data, "room_id", room_id);
    cJSON_AddNumberToObject(data, "duration_minutes", duration_minutes);

    if (started_at) {
        cJSON_AddStringToObject(data, "started_at", (const char *)started_at);
    } else {
        cJSON_AddNullToObject(data, "started_at");
    }

    if (deadline) {
        cJSON_AddStringToObject(data, "deadline", (const char *)deadline);
    } else {
        cJSON_AddNullToObject(data, "deadline");
    }

    sqlite3_finalize(stmt);

    /* Lay danh sach cau hoi va dap an cua phong khong kem is_correct */
    cJSON *questions = cJSON_CreateArray();
    const char *sql_q = "SELECT q.id, q.content, q.topic, q.difficulty, a.id, a.content "
                        "FROM room_questions rq "
                        "JOIN questions q ON q.id = rq.question_id "
                        "LEFT JOIN answers a ON a.question_id = q.id "
                        "WHERE rq.room_id = ? "
                        "ORDER BY rq.position ASC, a.id ASC;";

    if (sqlite3_prepare_v2(db, sql_q, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, room_id);
        cJSON *cur_q = NULL;
        int last_qid = -1;

        while (sqlite3_step(stmt) == SQLITE_ROW) {
            int qid = sqlite3_column_int(stmt, 0);
            if (qid != last_qid) {
                cur_q = cJSON_CreateObject();
                cJSON_AddNumberToObject(cur_q, "question_id", qid);
                cJSON_AddStringToObject(cur_q, "content", (const char *)sqlite3_column_text(stmt, 1));
                cJSON_AddStringToObject(cur_q, "topic", (const char *)sqlite3_column_text(stmt, 2));
                cJSON_AddStringToObject(cur_q, "difficulty", (const char *)sqlite3_column_text(stmt, 3));
                cJSON_AddItemToObject(cur_q, "answers", cJSON_CreateArray());
                cJSON_AddItemToArray(questions, cur_q);
                last_qid = qid;
            }

            if (sqlite3_column_type(stmt, 4) != SQLITE_NULL && cur_q) {
                cJSON *ans_obj = cJSON_CreateObject();
                cJSON_AddNumberToObject(ans_obj, "answer_id", sqlite3_column_int(stmt, 4));
                cJSON_AddStringToObject(ans_obj, "content", (const char *)sqlite3_column_text(stmt, 5));
                cJSON_AddItemToArray(cJSON_GetObjectItemCaseSensitive(cur_q, "answers"), ans_obj);
            }
        }
        sqlite3_finalize(stmt);
    }

    cJSON_AddItemToObject(data, "questions", questions);
    return data;
}

/* Ham chinh xu ly moi thong diep nhan duoc tu TCP Client */
void router_process_message(sqlite3 *db, int client_fd, const char *raw_json, size_t json_len)
{
    (void)json_len;

    /* 1. Phan tich cu phap JSON */
    cJSON *req = cJSON_Parse(raw_json);
    if (!req) {
        send_protocol_response(client_fd, "ERROR", NULL, 0, NULL,
                               "INVALID_REQUEST", "Request khong dung cau truc JSON");
        return;
    }

    /* 2. Kiem tra cac truong bat buoc: type, request_id, payload */
    cJSON *type_item = cJSON_GetObjectItemCaseSensitive(req, "type");
    cJSON *rid_item = cJSON_GetObjectItemCaseSensitive(req, "request_id");
    cJSON *payload = cJSON_GetObjectItemCaseSensitive(req, "payload");

    const char *rid = (cJSON_IsString(rid_item) && rid_item->valuestring) ? rid_item->valuestring : NULL;

    if (!cJSON_IsString(type_item) || !type_item->valuestring || !type_item->valuestring[0] ||
        strlen(type_item->valuestring) > 80 || !cJSON_IsObject(payload)) {
        send_protocol_response(client_fd, "ERROR", rid, 0, NULL,
                               "INVALID_REQUEST", "Request khong dung cau truc");
        cJSON_Delete(req);
        return;
    }

    const char *req_type = type_item->valuestring;
    char res_type[96];
    snprintf(res_type, sizeof(res_type), "%s_RESULT", req_type);

    /* 3. Kiem tra loai request hop le */
    if (!is_known_request(req_type)) {
        send_protocol_response(client_fd, res_type, rid, 0, NULL,
                               "UNKNOWN_REQUEST", "Loai request khong duoc ho tro");
        cJSON_Delete(req);
        return;
    }

    /* 4. Xu ly xac thuc: AUTH_LOGIN va AUTH_REGISTER khong yeu cau session token */
    int user_id = 0;
    int is_auth_request = (strcmp(req_type, REQ_AUTH_LOGIN) == 0 ||
                           strcmp(req_type, REQ_AUTH_REGISTER) == 0);

    if (!is_auth_request) {
        int auth_rc = authenticate_session(db, client_fd, req, &user_id);
        if (auth_rc != SESSION_SUCCESS) {
            const char *auth_msg = (auth_rc == SESSION_ERR_IP_MISMATCH)
                ? "Phien dang nhap khong khop dia chi IP"
                : "Chua dang nhap hoac phien da het han";
            send_protocol_response(client_fd, res_type, rid, 0, NULL, "UNAUTHORIZED", auth_msg);
            cJSON_Delete(req);
            return;
        }
    }

    /* 5. Dinh tuyen den tung chuc nang */
    cJSON *res_data = NULL;
    const char *err_code = NULL;
    const char *err_msg = NULL;
    int success = 0;

    /* --- AUTHENTICATION --- */
    if (strcmp(req_type, REQ_AUTH_LOGIN) == 0) {
        cJSON *user_item = cJSON_GetObjectItemCaseSensitive(payload, "username");
        cJSON *pass_item = cJSON_GetObjectItemCaseSensitive(payload, "password");

        if (!cJSON_IsString(user_item) || !cJSON_IsString(pass_item)) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "Thong tin dang nhap khong hop le";
        } else {
            int uid = auth_login(db, user_item->valuestring, pass_item->valuestring);
            if (uid > 0) {
                char client_ip[64] = {0};
                extract_client_ip(client_fd, req, client_ip, sizeof(client_ip));
                char *token = create_user_session(db, uid, client_ip);
                if (token) {
                    res_data = cJSON_CreateObject();
                    cJSON_AddNumberToObject(res_data, "user_id", uid);
                    cJSON_AddStringToObject(res_data, "username", user_item->valuestring);

                    /* Lay role cua nguoi dung */
                    sqlite3_stmt *st = NULL;
                    char role_str[32] = "USER";
                    if (sqlite3_prepare_v2(db, "SELECT role FROM users WHERE id = ?;", -1, &st, NULL) == SQLITE_OK) {
                        sqlite3_bind_int(st, 1, uid);
                        if (sqlite3_step(st) == SQLITE_ROW) {
                            const unsigned char *r = sqlite3_column_text(st, 0);
                            if (r) snprintf(role_str, sizeof(role_str), "%s", (const char *)r);
                        }
                        sqlite3_finalize(st);
                    }
                    cJSON_AddStringToObject(res_data, "role", role_str);
                    cJSON_AddStringToObject(res_data, "session_token", token);
                    if (client_ip[0] != '\0') {
                        cJSON_AddStringToObject(res_data, "ip_address", client_ip);
                    }
                    free(token);
                    user_id = uid;
                    success = 1;
                } else {
                    err_code = "DATABASE_ERROR";
                    err_msg = "Khong the tao phien dang nhap";
                }
            } else {
                err_code = "INVALID_CREDENTIALS";
                err_msg = "Sai ten dang nhap hoac mat khau";
            }
        }
    } else if (strcmp(req_type, REQ_AUTH_REGISTER) == 0) {
        cJSON *user_item = cJSON_GetObjectItemCaseSensitive(payload, "username");
        cJSON *pass_item = cJSON_GetObjectItemCaseSensitive(payload, "password");

        if (!cJSON_IsString(user_item) || !cJSON_IsString(pass_item)) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "Thong tin dang ky khong hop le";
        } else {
            int rc = auth_register(db, user_item->valuestring, pass_item->valuestring);
            if (rc == 0) {
                res_data = cJSON_CreateObject();
                cJSON_AddStringToObject(res_data, "username", user_item->valuestring);
                success = 1;
            } else if (rc == -2) {
                err_code = "USER_EXISTS";
                err_msg = "Ten dang nhap da ton tai";
            } else if (rc == -1) {
                err_code = "INVALID_PAYLOAD";
                err_msg = "Ten dang nhap (3-32 ky tu) hoac mat khau (toi thieu 8 ky tu) khong hop le";
            } else {
                err_code = "DATABASE_ERROR";
                err_msg = "Khong the tao tai khoan";
            }
        }
    } else if (strcmp(req_type, REQ_AUTH_LOGOUT) == 0) {
        if (revoke_user_session(db, req) == SESSION_SUCCESS) {
            res_data = cJSON_CreateObject();
            cJSON_AddBoolToObject(res_data, "logged_out", 1);
            success = 1;
        } else {
            err_code = "UNAUTHORIZED";
            err_msg = "Phien dang nhap khong con hieu luc";
        }
    } else if (strcmp(req_type, REQ_AUTH_PROFILE) == 0) {
        sqlite3_stmt *st = NULL;
        const char *sql_p = "SELECT id, username, role, created_at FROM users WHERE id = ?;";
        if (sqlite3_prepare_v2(db, sql_p, -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int(st, 1, user_id);
            if (sqlite3_step(st) == SQLITE_ROW) {
                res_data = cJSON_CreateObject();
                cJSON_AddNumberToObject(res_data, "user_id", sqlite3_column_int(st, 0));
                cJSON_AddStringToObject(res_data, "username", (const char *)sqlite3_column_text(st, 1));
                cJSON_AddStringToObject(res_data, "role", (const char *)sqlite3_column_text(st, 2));
                const unsigned char *created = sqlite3_column_text(st, 3);
                if (created) cJSON_AddStringToObject(res_data, "created_at", (const char *)created);
                char sess_ip[64] = {0};
                if (session_get_ip(db, request_session_token(req), sess_ip, sizeof(sess_ip)) == SESSION_SUCCESS &&
                    sess_ip[0] != '\0') {
                    cJSON_AddStringToObject(res_data, "ip_address", sess_ip);
                }
                success = 1;
            } else {
                err_code = "USER_NOT_FOUND";
                err_msg = "Khong tim thay nguoi dung";
            }
            sqlite3_finalize(st);
        } else {
            err_code = "DATABASE_ERROR";
            err_msg = "Loi co so du lieu";
        }
    } else if (strcmp(req_type, REQ_AUTH_UPDATE) == 0) {
        cJSON *u_item = cJSON_GetObjectItemCaseSensitive(payload, "username");
        if (!u_item) {
            u_item = cJSON_GetObjectItemCaseSensitive(payload, "new_username");
        }
        cJSON *cur_pw_item = cJSON_GetObjectItemCaseSensitive(payload, "current_password");
        cJSON *new_pw_item = cJSON_GetObjectItemCaseSensitive(payload, "new_password");

        int bad_types = (u_item && !cJSON_IsString(u_item)) ||
                        (cur_pw_item && !cJSON_IsString(cur_pw_item)) ||
                        (new_pw_item && !cJSON_IsString(new_pw_item));

        if (bad_types) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "Du lieu cap nhat tai khoan khong hop le";
        } else {
            const char *new_username = u_item ? u_item->valuestring : NULL;
            const char *cur_pw = cur_pw_item ? cur_pw_item->valuestring : NULL;
            const char *new_pw = new_pw_item ? new_pw_item->valuestring : NULL;

            int rc = auth_update(db, user_id, new_username, cur_pw, new_pw);
            if (rc == AUTH_SUCCESS) {
                res_data = cJSON_CreateObject();
                cJSON_AddNumberToObject(res_data, "user_id", user_id);
                if (new_username) {
                    cJSON_AddStringToObject(res_data, "username", new_username);
                }
                cJSON_AddBoolToObject(res_data, "updated", 1);
                success = 1;
            } else if (rc == AUTH_ERR_USER_EXISTS) {
                err_code = "USER_EXISTS";
                err_msg = "Ten dang nhap da ton tai";
            } else if (rc == AUTH_ERR_INVALID_CREDENTIALS) {
                err_code = "INVALID_CREDENTIALS";
                err_msg = "Mat khau hien tai khong dung";
            } else if (rc == AUTH_ERR_DATABASE || rc == AUTH_ERR_HASH_FAILED) {
                err_code = "DATABASE_ERROR";
                err_msg = "Khong the cap nhat tai khoan";
            } else {
                err_code = "INVALID_PAYLOAD";
                err_msg = "Thong tin cap nhat khong hop le";
            }
        }
    }

    /* --- ROOM MANAGEMENT --- */
    else if (strcmp(req_type, REQ_ROOM_CREATE) == 0) {
        cJSON *name_item = cJSON_GetObjectItemCaseSensitive(payload, "room_name");
        int q_count = get_json_int(payload, "question_count", 0);
        int duration = get_json_int(payload, "duration_minutes", 0);

        int valid_name = 0;
        if (cJSON_IsString(name_item) && name_item->valuestring) {
            for (const unsigned char *p = (const unsigned char *)name_item->valuestring; *p; p++) {
                if (!isspace(*p)) { valid_name = 1; break; }
            }
        }

        if (!valid_name || q_count <= 0 || duration <= 0) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "Thong tin phong khong hop le";
        } else {
            int new_room_id = room_create(db, user_id, name_item->valuestring, q_count, duration);
            if (new_room_id > 0) {
                res_data = cJSON_CreateObject();
                cJSON_AddNumberToObject(res_data, "room_id", new_room_id);
                cJSON_AddStringToObject(res_data, "status", "WAITING");
                success = 1;
            } else {
                err_code = "DATABASE_ERROR";
                err_msg = "Khong the tao phong thi";
            }
        }
    } else if (strcmp(req_type, REQ_ROOM_LIST) == 0) {
        char *rooms_str = room_list(db);
        if (rooms_str) {
            cJSON *parsed_rooms = cJSON_Parse(rooms_str);
            free(rooms_str);
            if (parsed_rooms) {
                res_data = cJSON_CreateObject();
                if (cJSON_IsArray(parsed_rooms)) {
                    cJSON_AddItemToObject(res_data, "rooms", parsed_rooms);
                } else {
                    cJSON_Delete(res_data);
                    res_data = parsed_rooms;
                }
                success = 1;
            } else {
                err_code = "DATABASE_ERROR";
                err_msg = "Loi dinh dang danh sach phong";
            }
        } else {
            err_code = "DATABASE_ERROR";
            err_msg = "Khong the truy van danh sach phong";
        }
    } else if (strcmp(req_type, REQ_ROOM_JOIN) == 0) {
        int r_id = get_json_int(payload, "room_id", 0);
        if (r_id <= 0) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "ID phong khong hop le";
        } else {
            int rc = room_join(db, r_id, user_id);
            if (rc == 0) {
                res_data = cJSON_CreateObject();
                cJSON_AddNumberToObject(res_data, "room_id", r_id);
                cJSON_AddStringToObject(res_data, "status", "WAITING");
                cJSON_AddBoolToObject(res_data, "joined", 1);
                success = 1;
            } else if (rc == -2) {
                err_code = "ROOM_NOT_FOUND";
                err_msg = "Phong khong ton tai";
            } else if (rc == -3) {
                err_code = "ROOM_NOT_WAITING";
                err_msg = "Phong khong con nhan thanh vien";
            } else if (rc == -4) {
                err_code = "ALREADY_JOINED";
                err_msg = "Da tham gia phong";
            } else {
                err_code = "DATABASE_ERROR";
                err_msg = "Khong the tham gia phong thi";
            }
        }
    } else if (strcmp(req_type, REQ_ROOM_START) == 0) {
        int r_id = get_json_int(payload, "room_id", 0);
        if (r_id <= 0) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "ID phong khong hop le";
        } else if (!is_admin_or_room_owner(db, user_id, r_id)) {
            err_code = "FORBIDDEN";
            err_msg = "Chi ADMIN hoac chu phong moi co quyen mo phong thi";
        } else {
            int rc = room_start(db, r_id);
            if (rc == 0) {
                res_data = cJSON_CreateObject();
                cJSON_AddNumberToObject(res_data, "room_id", r_id);
                cJSON_AddStringToObject(res_data, "status", "IN_PROGRESS");
                success = 1;
            } else if (rc == -2) {
                err_code = "ROOM_NOT_FOUND";
                err_msg = "Khong tim thay phong thi";
            } else if (rc == -3) {
                err_code = "ROOM_NOT_WAITING";
                err_msg = "Phong thi khong o trang thai cho";
            } else {
                err_code = "DATABASE_ERROR";
                err_msg = "Khong the mo phong thi";
            }
        }
    } else if (strcmp(req_type, REQ_ROOM_FINISH) == 0) {
        int r_id = get_json_int(payload, "room_id", 0);
        if (r_id <= 0) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "ID phong khong hop le";
        } else if (!is_admin_or_room_owner(db, user_id, r_id)) {
            err_code = "FORBIDDEN";
            err_msg = "Chi ADMIN hoac chu phong moi co quyen ket thuc phong thi";
        } else {
            int rc = room_finish(db, r_id);
            if (rc == 0) {
                exam_finalize_expired(db);
                res_data = cJSON_CreateObject();
                cJSON_AddNumberToObject(res_data, "room_id", r_id);
                cJSON_AddStringToObject(res_data, "status", "FINISHED");
                success = 1;
            } else if (rc == -2) {
                err_code = "ROOM_NOT_FOUND";
                err_msg = "Khong tim thay phong thi";
            } else {
                err_code = "DATABASE_ERROR";
                err_msg = "Khong the ket thuc phong thi";
            }
        }
    }

    /* --- EXAM & RESULTS --- */
    else if (strcmp(req_type, REQ_EXAM_START) == 0) {
        int r_id = get_json_int(payload, "room_id", 0);
        if (r_id <= 0) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "ID phong khong hop le";
        } else {
            int attempt_id = exam_start(db, r_id, user_id);
            if (attempt_id > 0) {
                res_data = build_exam_start_data(db, attempt_id, r_id);
                if (res_data) {
                    success = 1;
                } else {
                    err_code = "DATABASE_ERROR";
                    err_msg = "Khong the tao noi dung de thi";
                }
            } else {
                err_code = "EXAM_NOT_AVAILABLE";
                err_msg = "Khong the bat dau bai thi";
            }
        }
    } else if (strcmp(req_type, REQ_EXAM_ANSWER) == 0) {
        int attempt_id = get_json_int(payload, "attempt_id", 0);
        int question_id = get_json_int(payload, "question_id", 0);
        int answer_id = get_json_int(payload, "answer_id", 0);

        if (attempt_id <= 0 || question_id <= 0 || answer_id <= 0) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "Thong tin cau tra loi khong hop le";
        } else {
            int rc = exam_answer(db, attempt_id, user_id, question_id, answer_id);
            if (rc == 0) {
                res_data = cJSON_CreateObject();
                cJSON_AddNumberToObject(res_data, "attempt_id", attempt_id);
                cJSON_AddNumberToObject(res_data, "question_id", question_id);
                cJSON_AddNumberToObject(res_data, "answer_id", answer_id);
                cJSON_AddBoolToObject(res_data, "saved", 1);
                success = 1;
            } else {
                err_code = "INVALID_PAYLOAD";
                err_msg = "Khong the luu dap an";
            }
        }
    } else if (strcmp(req_type, REQ_EXAM_SUBMIT) == 0) {
        int attempt_id = get_json_int(payload, "attempt_id", 0);
        if (attempt_id <= 0) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "ID luot thi khong hop le";
        } else {
            int rc = exam_submit(db, attempt_id, user_id);
            if (rc == 0) {
                char *res_str = exam_result(db, attempt_id, user_id);
                if (res_str) {
                    res_data = cJSON_Parse(res_str);
                    free(res_str);
                    if (res_data) {
                        success = 1;
                    } else {
                        err_code = "DATABASE_ERROR";
                        err_msg = "Loi dinh dang ket qua";
                    }
                } else {
                    res_data = cJSON_CreateObject();
                    cJSON_AddNumberToObject(res_data, "attempt_id", attempt_id);
                    success = 1;
                }
            } else {
                err_code = "DATABASE_ERROR";
                err_msg = "Khong the nop bai thi";
            }
        }
    } else if (strcmp(req_type, REQ_EXAM_RESULT) == 0) {
        int attempt_id = get_json_int(payload, "attempt_id", 0);
        if (attempt_id <= 0) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "ID luot thi khong hop le";
        } else {
            char *res_str = exam_result(db, attempt_id, user_id);
            if (res_str) {
                res_data = cJSON_Parse(res_str);
                free(res_str);
                if (res_data) {
                    success = 1;
                } else {
                    err_code = "DATABASE_ERROR";
                    err_msg = "Loi doc ket qua thi";
                }
            } else {
                err_code = "ATTEMPT_NOT_FOUND";
                err_msg = "Luot thi khong ton tai hoac chua hoan thanh";
            }
        }
    } else if (strcmp(req_type, REQ_EXAM_HISTORY) == 0) {
        char *hist_str = exam_history(db, user_id);
        if (hist_str) {
            res_data = cJSON_Parse(hist_str);
            free(hist_str);
            if (res_data) {
                success = 1;
            } else {
                err_code = "DATABASE_ERROR";
                err_msg = "Loi doc lich su thi";
            }
        } else {
            res_data = cJSON_CreateObject();
            cJSON_AddArrayToObject(res_data, "attempts");
            success = 1;
        }
    } else if (strcmp(req_type, REQ_EXAM_REVIEW) == 0) {
        int attempt_id = get_json_int(payload, "attempt_id", 0);
        if (attempt_id <= 0) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "ID luot thi khong hop le";
        } else {
            exam_finalize_expired(db);
            sqlite3_stmt *st = NULL;
            const char *sql_att =
                "SELECT a.user_id, u.username, a.room_id, COALESCE(r.name, 'Luyện tập'), "
                "       COALESCE(r.status, 'FINISHED'), a.mode, a.submitted_at, COALESCE(a.score, 0) "
                "FROM exam_attempts a "
                "JOIN users u ON u.id = a.user_id "
                "LEFT JOIN rooms r ON r.id = a.room_id "
                "WHERE a.id = ?;";
            if (sqlite3_prepare_v2(db, sql_att, -1, &st, NULL) != SQLITE_OK) {
                err_code = "DATABASE_ERROR";
                err_msg = "Loi truy van bai lam";
            } else {
                sqlite3_bind_int(st, 1, attempt_id);
                if (sqlite3_step(st) != SQLITE_ROW) {
                    sqlite3_finalize(st);
                    err_code = "NOT_FOUND";
                    err_msg = "Khong tim thay bai lam";
                } else {
                    int owner_uid = sqlite3_column_int(st, 0);
                    const char *uname = (const char *)sqlite3_column_text(st, 1);
                    int r_id = sqlite3_column_type(st, 2) == SQLITE_NULL ? 0 : sqlite3_column_int(st, 2);
                    const char *rname = (const char *)sqlite3_column_text(st, 3);
                    const char *rstatus = (const char *)sqlite3_column_text(st, 4);
                    const char *mode = (const char *)sqlite3_column_text(st, 5);
                    const char *sub_at = (const char *)sqlite3_column_text(st, 6);
                    double score = sqlite3_column_double(st, 7);

                    int is_admin = is_admin_or_room_owner(db, user_id, r_id);
                    if (owner_uid != user_id && !is_admin) {
                        sqlite3_finalize(st);
                        err_code = "FORBIDDEN";
                        err_msg = "Ban khong co quyen xem bai lam nay";
                    } else if (!sub_at) {
                        sqlite3_finalize(st);
                        err_code = "EXAM_NOT_SUBMITTED";
                        err_msg = "Bai thi chua duoc nop";
                    } else if (strcmp(mode, "EXAM") == 0 && !is_admin && strcmp(rstatus, "FINISHED") != 0) {
                        sqlite3_finalize(st);
                        err_code = "ROOM_NOT_FINISHED";
                        err_msg = "Phong thi chua ket thuc";
                    } else {
                        res_data = cJSON_CreateObject();
                        cJSON_AddNumberToObject(res_data, "attempt_id", attempt_id);
                        cJSON_AddNumberToObject(res_data, "user_id", owner_uid);
                        cJSON_AddStringToObject(res_data, "username", uname ? uname : "");
                        if (r_id > 0) cJSON_AddNumberToObject(res_data, "room_id", r_id);
                        else cJSON_AddNullToObject(res_data, "room_id");
                        cJSON_AddStringToObject(res_data, "room_name", rname ? rname : "");
                        cJSON_AddStringToObject(res_data, "submitted_at", sub_at);
                        cJSON_AddNumberToObject(res_data, "score", score);

                        cJSON *q_arr = cJSON_CreateArray();
                        int correct_cnt = 0;
                        int total_q = 0;

                        const char *sql_q = strcmp(mode, "PRACTICE") == 0
                            ? "SELECT pq.position, q.id, q.content, q.topic, q.difficulty, aa.answer_id "
                              "FROM practice_questions pq "
                              "JOIN questions q ON q.id = pq.question_id "
                              "LEFT JOIN attempt_answers aa ON aa.attempt_id = pq.attempt_id AND aa.question_id = q.id "
                              "WHERE pq.attempt_id = ? ORDER BY pq.position ASC;"
                            : "SELECT rq.position, q.id, q.content, q.topic, q.difficulty, aa.answer_id "
                              "FROM room_questions rq "
                              "JOIN exam_attempts ea ON ea.room_id = rq.room_id "
                              "JOIN questions q ON q.id = rq.question_id "
                              "LEFT JOIN attempt_answers aa ON aa.attempt_id = ea.id AND aa.question_id = q.id "
                              "WHERE ea.id = ? ORDER BY rq.position ASC;";

                        sqlite3_stmt *sq = NULL;
                        if (sqlite3_prepare_v2(db, sql_q, -1, &sq, NULL) == SQLITE_OK) {
                            sqlite3_bind_int(sq, 1, attempt_id);
                            while (sqlite3_step(sq) == SQLITE_ROW) {
                                total_q++;
                                int pos = sqlite3_column_int(sq, 0);
                                int qid = sqlite3_column_int(sq, 1);
                                const char *qcontent = (const char *)sqlite3_column_text(sq, 2);
                                const char *qtopic = (const char *)sqlite3_column_text(sq, 3);
                                const char *qdiff = (const char *)sqlite3_column_text(sq, 4);
                                int sel_aid = sqlite3_column_type(sq, 5) == SQLITE_NULL ? 0 : sqlite3_column_int(sq, 5);

                                cJSON *qobj = cJSON_CreateObject();
                                cJSON_AddNumberToObject(qobj, "position", pos);
                                cJSON_AddNumberToObject(qobj, "question_id", qid);
                                cJSON_AddStringToObject(qobj, "content", qcontent ? qcontent : "");
                                cJSON_AddStringToObject(qobj, "topic", qtopic ? qtopic : "");
                                cJSON_AddStringToObject(qobj, "difficulty", qdiff ? qdiff : "");
                                if (sel_aid > 0) cJSON_AddNumberToObject(qobj, "selected_answer_id", sel_aid);
                                else cJSON_AddNullToObject(qobj, "selected_answer_id");

                                int correct_aid = 0;
                                cJSON *ans_arr = cJSON_CreateArray();
                                sqlite3_stmt *sa = NULL;
                                if (sqlite3_prepare_v2(db, "SELECT id, content, is_correct FROM answers WHERE question_id = ? ORDER BY id ASC;", -1, &sa, NULL) == SQLITE_OK) {
                                    sqlite3_bind_int(sa, 1, qid);
                                    while (sqlite3_step(sa) == SQLITE_ROW) {
                                        int aid = sqlite3_column_int(sa, 0);
                                        const char *acontent = (const char *)sqlite3_column_text(sa, 1);
                                        int is_corr = sqlite3_column_int(sa, 2);
                                        if (is_corr) correct_aid = aid;
                                        cJSON *aobj = cJSON_CreateObject();
                                        cJSON_AddNumberToObject(aobj, "answer_id", aid);
                                        cJSON_AddStringToObject(aobj, "content", acontent ? acontent : "");
                                        cJSON_AddItemToArray(ans_arr, aobj);
                                    }
                                    sqlite3_finalize(sa);
                                }
                                cJSON_AddNumberToObject(qobj, "correct_answer_id", correct_aid);
                                const char *res_str = "UNANSWERED";
                                if (sel_aid > 0) {
                                    if (sel_aid == correct_aid) {
                                        res_str = "CORRECT";
                                        correct_cnt++;
                                    } else {
                                        res_str = "WRONG";
                                    }
                                }
                                cJSON_AddStringToObject(qobj, "result", res_str);
                                cJSON_AddItemToObject(qobj, "answers", ans_arr);
                                cJSON_AddItemToArray(q_arr, qobj);
                            }
                            sqlite3_finalize(sq);
                        }
                        sqlite3_finalize(st);
                        cJSON_AddNumberToObject(res_data, "correct_count", correct_cnt);
                        cJSON_AddNumberToObject(res_data, "total_questions", total_q);
                        cJSON_AddItemToObject(res_data, "questions", q_arr);
                        success = 1;
                    }
                }
            }
        }
    } else if (strcmp(req_type, REQ_ROOM_RESULT) == 0) {
        int r_id = get_json_int(payload, "room_id", 0);
        if (r_id <= 0) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "ID phong khong hop le";
        } else if (!is_admin_or_room_owner(db, user_id, r_id)) {
            err_code = "FORBIDDEN";
            err_msg = "Chi ADMIN hoac chu phong moi co quyen xem thong ke phong";
        } else {
            exam_finalize_expired(db);
            sqlite3_stmt *st = NULL;
            const char *sql_r = "SELECT name, status, question_count, duration_minutes FROM rooms WHERE id = ?;";
            if (sqlite3_prepare_v2(db, sql_r, -1, &st, NULL) != SQLITE_OK) {
                err_code = "DATABASE_ERROR";
                err_msg = "Loi truy van phong thi";
            } else {
                sqlite3_bind_int(st, 1, r_id);
                if (sqlite3_step(st) != SQLITE_ROW) {
                    sqlite3_finalize(st);
                    err_code = "ROOM_NOT_FOUND";
                    err_msg = "Khong tim thay phong thi";
                } else {
                    const char *rname = (const char *)sqlite3_column_text(st, 0);
                    const char *rstatus = (const char *)sqlite3_column_text(st, 1);
                    int qcount = sqlite3_column_int(st, 2);
                    int dur = sqlite3_column_int(st, 3);

                    res_data = cJSON_CreateObject();
                    cJSON_AddNumberToObject(res_data, "room_id", r_id);
                    cJSON_AddStringToObject(res_data, "room_name", rname ? rname : "");
                    cJSON_AddStringToObject(res_data, "status", rstatus ? rstatus : "WAITING");
                    cJSON_AddNumberToObject(res_data, "question_count", qcount);
                    cJSON_AddNumberToObject(res_data, "duration_minutes", dur);
                    sqlite3_finalize(st);

                    int member_cnt = 0, sub_cnt = 0, in_prog_cnt = 0;
                    sqlite3_stmt *sc = NULL;
                    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM room_members WHERE room_id = ?;", -1, &sc, NULL) == SQLITE_OK) {
                        sqlite3_bind_int(sc, 1, r_id);
                        if (sqlite3_step(sc) == SQLITE_ROW) member_cnt = sqlite3_column_int(sc, 0);
                        sqlite3_finalize(sc);
                    }
                    if (sqlite3_prepare_v2(db,
                            "SELECT SUM(CASE WHEN submitted_at IS NOT NULL THEN 1 ELSE 0 END), "
                            "       SUM(CASE WHEN submitted_at IS NULL THEN 1 ELSE 0 END) "
                            "FROM exam_attempts WHERE room_id = ? AND mode = 'EXAM';",
                            -1, &sc, NULL) == SQLITE_OK) {
                        sqlite3_bind_int(sc, 1, r_id);
                        if (sqlite3_step(sc) == SQLITE_ROW) {
                            sub_cnt = sqlite3_column_int(sc, 0);
                            in_prog_cnt = sqlite3_column_int(sc, 1);
                        }
                        sqlite3_finalize(sc);
                    }
                    int not_started = member_cnt - sub_cnt - in_prog_cnt;
                    if (not_started < 0) not_started = 0;

                    cJSON_AddNumberToObject(res_data, "member_count", member_cnt);
                    cJSON_AddNumberToObject(res_data, "submitted_count", sub_cnt);
                    cJSON_AddNumberToObject(res_data, "in_progress_count", in_prog_cnt);
                    cJSON_AddNumberToObject(res_data, "not_started_count", not_started);

                    cJSON *results = cJSON_CreateArray();
                    double sum_score = 0.0, max_score = -1.0, min_score = 11.0;
                    int res_cnt = 0;

                    const char *sql_res =
                        "SELECT a.id, a.user_id, u.username, COALESCE(a.score, 0), "
                        "       CAST((julianday(a.submitted_at) - julianday(a.started_at)) * 86400 AS INTEGER), "
                        "       a.submitted_at "
                        "FROM exam_attempts a "
                        "JOIN users u ON u.id = a.user_id "
                        "WHERE a.room_id = ? AND a.mode = 'EXAM' AND a.submitted_at IS NOT NULL "
                        "ORDER BY a.score DESC, 5 ASC;";
                    if (sqlite3_prepare_v2(db, sql_res, -1, &sc, NULL) == SQLITE_OK) {
                        sqlite3_bind_int(sc, 1, r_id);
                        while (sqlite3_step(sc) == SQLITE_ROW) {
                            int aid = sqlite3_column_int(sc, 0);
                            int uid = sqlite3_column_int(sc, 1);
                            const char *uname = (const char *)sqlite3_column_text(sc, 2);
                            double score = sqlite3_column_double(sc, 3);
                            int dur_sec = sqlite3_column_int(sc, 4);
                            if (dur_sec < 0) dur_sec = 0;
                            const char *sub_at = (const char *)sqlite3_column_text(sc, 5);

                            int corr = (int)((score * qcount) / 10.0 + 0.5);
                            cJSON *robj = cJSON_CreateObject();
                            cJSON_AddNumberToObject(robj, "attempt_id", aid);
                            cJSON_AddNumberToObject(robj, "user_id", uid);
                            cJSON_AddStringToObject(robj, "username", uname ? uname : "");
                            cJSON_AddNumberToObject(robj, "score", score);
                            cJSON_AddNumberToObject(robj, "correct_count", corr);
                            cJSON_AddNumberToObject(robj, "total_questions", qcount);
                            cJSON_AddNumberToObject(robj, "duration_seconds", dur_sec);
                            cJSON_AddStringToObject(robj, "submitted_at", sub_at ? sub_at : "");
                            cJSON_AddItemToArray(results, robj);

                            sum_score += score;
                            if (score > max_score) max_score = score;
                            if (score < min_score) min_score = score;
                            res_cnt++;
                        }
                        sqlite3_finalize(sc);
                    }

                    if (res_cnt > 0) {
                        cJSON_AddNumberToObject(res_data, "average_score", sum_score / res_cnt);
                        cJSON_AddNumberToObject(res_data, "highest_score", max_score);
                        cJSON_AddNumberToObject(res_data, "lowest_score", min_score);
                    } else {
                        cJSON_AddNullToObject(res_data, "average_score");
                        cJSON_AddNullToObject(res_data, "highest_score");
                        cJSON_AddNullToObject(res_data, "lowest_score");
                    }
                    cJSON_AddItemToObject(res_data, "results", results);

                    cJSON *not_started_arr = cJSON_CreateArray();
                    const char *sql_ns =
                        "SELECT u.id, u.username "
                        "FROM room_members rm "
                        "JOIN users u ON u.id = rm.user_id "
                        "WHERE rm.room_id = ? "
                        "  AND NOT EXISTS (SELECT 1 FROM exam_attempts a WHERE a.room_id = rm.room_id AND a.user_id = rm.user_id AND a.mode = 'EXAM') "
                        "ORDER BY u.username ASC;";
                    if (sqlite3_prepare_v2(db, sql_ns, -1, &sc, NULL) == SQLITE_OK) {
                        sqlite3_bind_int(sc, 1, r_id);
                        while (sqlite3_step(sc) == SQLITE_ROW) {
                            cJSON *uobj = cJSON_CreateObject();
                            cJSON_AddNumberToObject(uobj, "user_id", sqlite3_column_int(sc, 0));
                            const char *uname = (const char *)sqlite3_column_text(sc, 1);
                            cJSON_AddStringToObject(uobj, "username", uname ? uname : "");
                            cJSON_AddItemToArray(not_started_arr, uobj);
                        }
                        sqlite3_finalize(sc);
                    }
                    cJSON_AddItemToObject(res_data, "not_started", not_started_arr);
                    success = 1;
                }
            }
        }
    } else if (strcmp(req_type, REQ_PRACTICE_START) == 0) {
        cJSON *topic_item = cJSON_GetObjectItemCaseSensitive(payload, "topic");
        cJSON *difficulty_item = cJSON_GetObjectItemCaseSensitive(payload, "difficulty");
        int subject_id = get_json_int(payload, "subject_id", 0);
        int chapter_id = get_json_int(payload, "chapter_id", 0);
        int lesson_id = get_json_int(payload, "lesson_id", 0);
        int topic_id = get_json_int(payload, "topic_id", 0);
        int num_questions = 0;
        const char *topic = NULL;
        const char *difficulty = NULL;
        int filters_valid = 1;

        if (topic_item && !cJSON_IsNull(topic_item)) {
            if (cJSON_IsString(topic_item)) topic = topic_item->valuestring;
            else filters_valid = 0;
        }
        if (difficulty_item && !cJSON_IsNull(difficulty_item)) {
            if (cJSON_IsString(difficulty_item)) difficulty = difficulty_item->valuestring;
            else filters_valid = 0;
        }

        if (!filters_valid || !get_json_integer(payload, "num_questions", &num_questions) ||
            num_questions < 1 || num_questions > 50) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "Thong tin luyen tap khong hop le";
        } else {
            int authorized_user = 0;
            int auth_rc = rbac_authorize(db, request_session_token(req),
                                        RBAC_ACTION_PRACTICE_START, &authorized_user);
            if (auth_rc != RBAC_PERMITTED) {
                err_code = auth_rc == RBAC_ERR_UNAUTHORIZED ? "UNAUTHORIZED" :
                           auth_rc == RBAC_ERR_FORBIDDEN ? "FORBIDDEN" : "DATABASE_ERROR";
                err_msg = "Khong du quyen bat dau luyen tap";
            } else {
                char *questions_json = NULL;
                int rc;
                if (subject_id > 0 || chapter_id > 0 || lesson_id > 0 || topic_id > 0) {
                    rc = practice_start_balanced_ex(db, authorized_user,
                                                    subject_id, chapter_id, lesson_id, topic_id,
                                                    difficulty, num_questions, &questions_json);
                } else {
                    rc = practice_start(db, authorized_user, topic, difficulty,
                                        num_questions, &questions_json);
                }
                if (rc > 0 && questions_json) {
                    res_data = cJSON_Parse(questions_json);
                    if (res_data) {
                        user_id = authorized_user;
                        success = 1;
                    } else {
                        err_code = "DATABASE_ERROR";
                        err_msg = "Khong the doc danh sach cau hoi luyen tap";
                    }
                } else if (rc == PRACTICE_ERR_NOT_ENOUGH_QUESTIONS) {
                    err_code = "NOT_ENOUGH_QUESTIONS";
                    err_msg = "Ngan hang khong du cau hoi theo bo loc";
                } else {
                    err_code = rc == PRACTICE_ERR_DATABASE ? "DATABASE_ERROR" : "INVALID_PAYLOAD";
                    err_msg = "Khong the bat dau luyen tap";
                }
                free(questions_json);
            }
        }
    } else if (strcmp(req_type, REQ_PRACTICE_SUBMIT) == 0) {
        int attempt_id = 0;
        cJSON *answers = cJSON_GetObjectItemCaseSensitive(payload, "answers");
        if (!get_json_integer(payload, "attempt_id", &attempt_id) || attempt_id <= 0 ||
            !cJSON_IsArray(answers)) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "Thong tin nop bai luyen tap khong hop le";
        } else {
            int authorized_user = 0;
            int auth_rc = rbac_authorize(db, request_session_token(req),
                                        RBAC_ACTION_PRACTICE_SUBMIT, &authorized_user);
            int owner_rc = auth_rc == RBAC_PERMITTED
                ? rbac_check_attempt_ownership(db, request_session_token(req), attempt_id, NULL)
                : auth_rc;
            if (auth_rc != RBAC_PERMITTED || owner_rc != RBAC_PERMITTED) {
                int rbac_rc = auth_rc != RBAC_PERMITTED ? auth_rc : owner_rc;
                err_code = rbac_rc == RBAC_ERR_UNAUTHORIZED ? "UNAUTHORIZED" :
                           rbac_rc == RBAC_ERR_NOT_FOUND ? "ATTEMPT_NOT_FOUND" :
                           rbac_rc == RBAC_ERR_FORBIDDEN ? "FORBIDDEN" : "DATABASE_ERROR";
                err_msg = "Khong du quyen nop luot luyen tap nay";
            } else {
                char *answers_json = cJSON_PrintUnformatted(answers);
                char *result_json = NULL;
                int rc = answers_json
                    ? practice_submit(db, attempt_id, authorized_user, answers_json, &result_json)
                    : PRACTICE_ERR_MEMORY;
                free(answers_json);

                if (rc == PRACTICE_SUCCESS && result_json) {
                    res_data = cJSON_Parse(result_json);
                    if (res_data) {
                        user_id = authorized_user;
                        success = 1;
                    } else {
                        err_code = "DATABASE_ERROR";
                        err_msg = "Khong the doc ket qua luyen tap";
                    }
                } else if (rc == PRACTICE_ERR_ALREADY_DONE) {
                    err_code = "EXAM_ALREADY_SUBMITTED";
                    err_msg = "Luot luyen tap da duoc nop";
                } else if (rc == PRACTICE_ERR_INVALID_ANSWER) {
                    err_code = "INVALID_ANSWER";
                    err_msg = "Dap an khong thuoc bo cau hoi luyen tap";
                } else {
                    err_code = rc == PRACTICE_ERR_DATABASE ? "DATABASE_ERROR" : "INVALID_PAYLOAD";
                    err_msg = "Khong the nop bai luyen tap";
                }
                free(result_json);
            }
        }
    } else if (strcmp(req_type, REQ_QUESTION_LIST) == 0) {
        cJSON *topic_item = cJSON_GetObjectItemCaseSensitive(payload, "topic");
        cJSON *difficulty_item = cJSON_GetObjectItemCaseSensitive(payload, "difficulty");
        cJSON *limit_item = cJSON_GetObjectItemCaseSensitive(payload, "limit");
        cJSON *offset_item = cJSON_GetObjectItemCaseSensitive(payload, "offset");
        const char *topic = NULL;
        const char *difficulty = NULL;
        int limit = 20;
        int offset = 0;
        int valid = 1;

        if (topic_item && !cJSON_IsNull(topic_item)) {
            if (cJSON_IsString(topic_item)) topic = topic_item->valuestring;
            else valid = 0;
        }
        if (difficulty_item && !cJSON_IsNull(difficulty_item)) {
            if (cJSON_IsString(difficulty_item)) difficulty = difficulty_item->valuestring;
            else valid = 0;
        }
        if (limit_item && !get_json_integer(payload, "limit", &limit)) valid = 0;
        if (offset_item && !get_json_integer(payload, "offset", &offset)) valid = 0;

        if (!valid) {
            err_code = "INVALID_PAYLOAD";
            err_msg = "Bo loc cau hoi khong hop le";
        } else {
            int authorized_user = 0;
            int auth_rc = rbac_authorize(db, request_session_token(req),
                                        RBAC_ACTION_QUESTION_READ_PUBLIC, &authorized_user);
            if (auth_rc != RBAC_PERMITTED) {
                err_code = auth_rc == RBAC_ERR_UNAUTHORIZED ? "UNAUTHORIZED" :
                           auth_rc == RBAC_ERR_FORBIDDEN ? "FORBIDDEN" : "DATABASE_ERROR";
                err_msg = "Khong du quyen xem cau hoi";
            } else {
                char *questions_json = NULL;
                int rc = question_list(db, topic, difficulty, limit, offset, &questions_json);
                if (rc == QUESTION_SUCCESS && questions_json) {
                    res_data = cJSON_Parse(questions_json);
                    if (res_data) {
                        user_id = authorized_user;
                        success = 1;
                    } else {
                        err_code = "DATABASE_ERROR";
                        err_msg = "Khong the doc danh sach cau hoi";
                    }
                } else {
                    err_code = rc == QUESTION_ERR_DATABASE ? "DATABASE_ERROR" : "INVALID_PAYLOAD";
                    err_msg = "Khong the lay danh sach cau hoi";
                }
                free(questions_json);
            }
        }
    } else if (strcmp(req_type, REQ_QUESTION_CREATE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_QUESTION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) {
            err_code = map_rbac_err(auth_rc);
            err_msg = "Khong du quyen tao cau hoi";
        } else {
            const char *content = get_json_str(payload, "content");
            const char *topic = get_json_str(payload, "topic");
            const char *difficulty = get_json_str(payload, "difficulty");
            cJSON *ans = cJSON_GetObjectItemCaseSensitive(payload, "answers");
            int topic_id = get_json_int(payload, "topic_id", 0);
            char *ans_json = cJSON_IsArray(ans) ? cJSON_PrintUnformatted(ans) : NULL;
            int new_qid = 0;
            int rc = (content && topic && difficulty && ans_json)
                ? question_create(db, content, topic, difficulty, ans_json, &new_qid)
                : QUESTION_ERR_INVALID_PARAM;
            free(ans_json);
            if (rc == QUESTION_SUCCESS) {
                if (topic_id > 0) {
                    question_classification_assign(db, new_qid, topic_id);
                }
                res_data = cJSON_CreateObject();
                cJSON_AddNumberToObject(res_data, "question_id", new_qid);
                user_id = auth_uid;
                success = 1;
            } else {
                err_code = rc == QUESTION_ERR_DATABASE ? "DATABASE_ERROR" : "INVALID_PAYLOAD";
                err_msg = "Khong the tao cau hoi";
            }
        }
    } else if (strcmp(req_type, REQ_QUESTION_DETAIL) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_QUESTION_READ_DETAIL_ADMIN, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) {
            err_code = map_rbac_err(auth_rc);
            err_msg = "Khong du quyen xem chi tiet cau hoi";
        } else {
            int qid = get_json_int(payload, "question_id", 0);
            char *out_json = NULL;
            int rc = question_get_detail(db, qid, &out_json);
            if (rc == QUESTION_SUCCESS && out_json) {
                res_data = cJSON_Parse(out_json);
                if (res_data) { user_id = auth_uid; success = 1; }
                else { err_code = "DATABASE_ERROR"; err_msg = "Loi doc chi tiet cau hoi"; }
            } else {
                err_code = rc == QUESTION_ERR_NOT_FOUND ? "NOT_FOUND" : "INVALID_PAYLOAD";
                err_msg = "Khong tim thay cau hoi";
            }
            free(out_json);
        }
    } else if (strcmp(req_type, REQ_QUESTION_UPDATE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_QUESTION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) {
            err_code = map_rbac_err(auth_rc);
            err_msg = "Khong du quyen cap nhat cau hoi";
        } else {
            int qid = get_json_int(payload, "question_id", 0);
            const char *content = get_json_str(payload, "content");
            const char *topic = get_json_str(payload, "topic");
            const char *difficulty = get_json_str(payload, "difficulty");
            cJSON *ans = cJSON_GetObjectItemCaseSensitive(payload, "answers");
            char *ans_json = cJSON_IsArray(ans) ? cJSON_PrintUnformatted(ans) : NULL;
            int rc = question_update(db, qid, content, topic, difficulty, ans_json);
            free(ans_json);
            if (rc == QUESTION_SUCCESS) {
                res_data = cJSON_CreateObject();
                cJSON_AddNumberToObject(res_data, "question_id", qid);
                cJSON_AddBoolToObject(res_data, "updated", 1);
                user_id = auth_uid;
                success = 1;
            } else {
                err_code = rc == QUESTION_ERR_NOT_FOUND ? "NOT_FOUND" :
                           rc == QUESTION_ERR_IN_USE ? "QUESTION_IN_USE" : "INVALID_PAYLOAD";
                err_msg = rc == QUESTION_ERR_IN_USE ? "Cau hoi da duoc su dung, khong the sua" : "Khong the cap nhat cau hoi";
            }
        }
    } else if (strcmp(req_type, REQ_QUESTION_DELETE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_QUESTION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) {
            err_code = map_rbac_err(auth_rc);
            err_msg = "Khong du quyen xoa cau hoi";
        } else {
            int qid = get_json_int(payload, "question_id", 0);
            int rc = question_delete(db, qid);
            if (rc == QUESTION_SUCCESS) {
                res_data = cJSON_CreateObject();
                cJSON_AddNumberToObject(res_data, "question_id", qid);
                cJSON_AddBoolToObject(res_data, "deleted", 1);
                user_id = auth_uid;
                success = 1;
            } else {
                err_code = rc == QUESTION_ERR_NOT_FOUND ? "NOT_FOUND" :
                           rc == QUESTION_ERR_IN_USE ? "QUESTION_IN_USE" : "INVALID_PAYLOAD";
                err_msg = rc == QUESTION_ERR_IN_USE ? "Cau hoi da duoc su dung, khong the xoa" : "Khong the xoa cau hoi";
            }
        }
    } else if (strcmp(req_type, REQ_SUBJECT_CREATE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen quan ly danh muc"; }
        else {
            int sid = 0;
            int rc = classification_subject_create(db, get_json_str(payload, "code"), get_json_str(payload, "name"), get_json_str(payload, "description"), &sid);
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "subject_id", sid); user_id = auth_uid; success = 1; }
            else { err_code = "INVALID_PAYLOAD"; err_msg = "Khong the tao mon hoc"; }
        }
    } else if (strcmp(req_type, REQ_SUBJECT_LIST) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_READ, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xem danh muc"; }
        else {
            char *out_json = NULL;
            int rc = classification_subject_list(db, get_json_int(payload, "limit", 50), get_json_int(payload, "offset", 0), &out_json);
            if (rc == 0 && out_json) { res_data = cJSON_Parse(out_json); user_id = auth_uid; success = (res_data != NULL); }
            else { err_code = "DATABASE_ERROR"; err_msg = "Khong the tai danh sach mon hoc"; }
            free(out_json);
        }
    } else if (strcmp(req_type, REQ_SUBJECT_GET) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_READ, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xem danh muc"; }
        else {
            char *out_json = NULL;
            int rc = classification_subject_get(db, get_json_int(payload, "subject_id", 0), &out_json);
            if (rc == 0 && out_json) { res_data = cJSON_Parse(out_json); user_id = auth_uid; success = (res_data != NULL); }
            else { err_code = "NOT_FOUND"; err_msg = "Khong tim thay mon hoc"; }
            free(out_json);
        }
    } else if (strcmp(req_type, REQ_SUBJECT_UPDATE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen cap nhat danh muc"; }
        else {
            int sid = get_json_int(payload, "subject_id", 0);
            int rc = classification_subject_update(db, sid, get_json_str(payload, "code"), get_json_str(payload, "name"), get_json_str(payload, "description"));
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "subject_id", sid); cJSON_AddBoolToObject(res_data, "updated", 1); user_id = auth_uid; success = 1; }
            else { err_code = "INVALID_PAYLOAD"; err_msg = "Khong the cap nhat mon hoc"; }
        }
    } else if (strcmp(req_type, REQ_SUBJECT_DELETE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xoa danh muc"; }
        else {
            int sid = get_json_int(payload, "subject_id", 0);
            int rc = classification_subject_delete(db, sid);
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "subject_id", sid); cJSON_AddBoolToObject(res_data, "deleted", 1); user_id = auth_uid; success = 1; }
            else { err_code = "IN_USE"; err_msg = "Khong the xoa mon hoc"; }
        }
    } else if (strcmp(req_type, REQ_CHAPTER_CREATE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen quan ly danh muc"; }
        else {
            int cid = 0;
            int rc = classification_chapter_create(db, get_json_int(payload, "subject_id", 0), get_json_int(payload, "order_index", 0), get_json_str(payload, "name"), get_json_str(payload, "description"), &cid);
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "chapter_id", cid); user_id = auth_uid; success = 1; }
            else { err_code = "INVALID_PAYLOAD"; err_msg = "Khong the tao chuong"; }
        }
    } else if (strcmp(req_type, REQ_CHAPTER_LIST) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_READ, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xem danh muc"; }
        else {
            char *out_json = NULL;
            int rc = classification_chapter_list(db, get_json_int(payload, "subject_id", 0), get_json_int(payload, "limit", 50), get_json_int(payload, "offset", 0), &out_json);
            if (rc == 0 && out_json) { res_data = cJSON_Parse(out_json); user_id = auth_uid; success = (res_data != NULL); }
            else { err_code = "DATABASE_ERROR"; err_msg = "Khong the tai danh sach chuong"; }
            free(out_json);
        }
    } else if (strcmp(req_type, REQ_CHAPTER_GET) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_READ, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xem danh muc"; }
        else {
            char *out_json = NULL;
            int rc = classification_chapter_get(db, get_json_int(payload, "chapter_id", 0), &out_json);
            if (rc == 0 && out_json) { res_data = cJSON_Parse(out_json); user_id = auth_uid; success = (res_data != NULL); }
            else { err_code = "NOT_FOUND"; err_msg = "Khong tim thay chuong"; }
            free(out_json);
        }
    } else if (strcmp(req_type, REQ_CHAPTER_UPDATE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen cap nhat danh muc"; }
        else {
            int cid = get_json_int(payload, "chapter_id", 0);
            int rc = classification_chapter_update(db, cid, get_json_int(payload, "order_index", 0), get_json_str(payload, "name"), get_json_str(payload, "description"));
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "chapter_id", cid); cJSON_AddBoolToObject(res_data, "updated", 1); user_id = auth_uid; success = 1; }
            else { err_code = "INVALID_PAYLOAD"; err_msg = "Khong the cap nhat chuong"; }
        }
    } else if (strcmp(req_type, REQ_CHAPTER_DELETE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xoa danh muc"; }
        else {
            int cid = get_json_int(payload, "chapter_id", 0);
            int rc = classification_chapter_delete(db, cid);
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "chapter_id", cid); cJSON_AddBoolToObject(res_data, "deleted", 1); user_id = auth_uid; success = 1; }
            else { err_code = "IN_USE"; err_msg = "Khong the xoa chuong"; }
        }
    } else if (strcmp(req_type, REQ_LESSON_CREATE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen quan ly danh muc"; }
        else {
            int lid = 0;
            int rc = classification_lesson_create(db, get_json_int(payload, "chapter_id", 0), get_json_int(payload, "order_index", 0), get_json_str(payload, "name"), get_json_str(payload, "description"), &lid);
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "lesson_id", lid); user_id = auth_uid; success = 1; }
            else { err_code = "INVALID_PAYLOAD"; err_msg = "Khong the tao bai hoc"; }
        }
    } else if (strcmp(req_type, REQ_LESSON_LIST) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_READ, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xem danh muc"; }
        else {
            char *out_json = NULL;
            int rc = classification_lesson_list(db, get_json_int(payload, "chapter_id", 0), get_json_int(payload, "limit", 50), get_json_int(payload, "offset", 0), &out_json);
            if (rc == 0 && out_json) { res_data = cJSON_Parse(out_json); user_id = auth_uid; success = (res_data != NULL); }
            else { err_code = "DATABASE_ERROR"; err_msg = "Khong the tai danh sach bai hoc"; }
            free(out_json);
        }
    } else if (strcmp(req_type, REQ_LESSON_GET) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_READ, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xem danh muc"; }
        else {
            char *out_json = NULL;
            int rc = classification_lesson_get(db, get_json_int(payload, "lesson_id", 0), &out_json);
            if (rc == 0 && out_json) { res_data = cJSON_Parse(out_json); user_id = auth_uid; success = (res_data != NULL); }
            else { err_code = "NOT_FOUND"; err_msg = "Khong tim thay bai hoc"; }
            free(out_json);
        }
    } else if (strcmp(req_type, REQ_LESSON_UPDATE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen cap nhat danh muc"; }
        else {
            int lid = get_json_int(payload, "lesson_id", 0);
            int rc = classification_lesson_update(db, lid, get_json_int(payload, "order_index", 0), get_json_str(payload, "name"), get_json_str(payload, "description"));
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "lesson_id", lid); cJSON_AddBoolToObject(res_data, "updated", 1); user_id = auth_uid; success = 1; }
            else { err_code = "INVALID_PAYLOAD"; err_msg = "Khong the cap nhat bai hoc"; }
        }
    } else if (strcmp(req_type, REQ_LESSON_DELETE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xoa danh muc"; }
        else {
            int lid = get_json_int(payload, "lesson_id", 0);
            int rc = classification_lesson_delete(db, lid);
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "lesson_id", lid); cJSON_AddBoolToObject(res_data, "deleted", 1); user_id = auth_uid; success = 1; }
            else { err_code = "IN_USE"; err_msg = "Khong the xoa bai hoc"; }
        }
    } else if (strcmp(req_type, REQ_TOPIC_CREATE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen quan ly danh muc"; }
        else {
            int tid = 0;
            int rc = classification_topic_create(db, get_json_int(payload, "lesson_id", 0), get_json_str(payload, "name"), get_json_str(payload, "description"), &tid);
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "topic_id", tid); user_id = auth_uid; success = 1; }
            else { err_code = "INVALID_PAYLOAD"; err_msg = "Khong the tao chu de"; }
        }
    } else if (strcmp(req_type, REQ_TOPIC_LIST) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_READ, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xem danh muc"; }
        else {
            char *out_json = NULL;
            int rc = classification_topic_list(db, get_json_int(payload, "lesson_id", 0), get_json_int(payload, "limit", 50), get_json_int(payload, "offset", 0), &out_json);
            if (rc == 0 && out_json) { res_data = cJSON_Parse(out_json); user_id = auth_uid; success = (res_data != NULL); }
            else { err_code = "DATABASE_ERROR"; err_msg = "Khong the tai danh sach chu de"; }
            free(out_json);
        }
    } else if (strcmp(req_type, REQ_TOPIC_GET) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_READ, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xem danh muc"; }
        else {
            char *out_json = NULL;
            int rc = classification_topic_get(db, get_json_int(payload, "topic_id", 0), &out_json);
            if (rc == 0 && out_json) { res_data = cJSON_Parse(out_json); user_id = auth_uid; success = (res_data != NULL); }
            else { err_code = "NOT_FOUND"; err_msg = "Khong tim thay chu de"; }
            free(out_json);
        }
    } else if (strcmp(req_type, REQ_TOPIC_UPDATE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen cap nhat danh muc"; }
        else {
            int tid = get_json_int(payload, "topic_id", 0);
            int rc = classification_topic_update(db, tid, get_json_str(payload, "name"), get_json_str(payload, "description"));
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "topic_id", tid); cJSON_AddBoolToObject(res_data, "updated", 1); user_id = auth_uid; success = 1; }
            else { err_code = "INVALID_PAYLOAD"; err_msg = "Khong the cap nhat chu de"; }
        }
    } else if (strcmp(req_type, REQ_TOPIC_DELETE) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_MANAGE, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xoa danh muc"; }
        else {
            int tid = get_json_int(payload, "topic_id", 0);
            int rc = classification_topic_delete(db, tid);
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "topic_id", tid); cJSON_AddBoolToObject(res_data, "deleted", 1); user_id = auth_uid; success = 1; }
            else { err_code = "IN_USE"; err_msg = "Khong the xoa chu de"; }
        }
    } else if (strcmp(req_type, REQ_QCLASS_ASSIGN) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_QUESTION_ASSIGN_TOPIC, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen gan chu de"; }
        else {
            int qid = get_json_int(payload, "question_id", 0);
            int tid = get_json_int(payload, "topic_id", 0);
            int rc = question_classification_assign(db, qid, tid);
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "question_id", qid); cJSON_AddNumberToObject(res_data, "topic_id", tid); user_id = auth_uid; success = 1; }
            else { err_code = "INVALID_PAYLOAD"; err_msg = "Khong the gan chu de cho cau hoi"; }
        }
    } else if (strcmp(req_type, REQ_QCLASS_UNASSIGN) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_QUESTION_ASSIGN_TOPIC, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen go chu de"; }
        else {
            int qid = get_json_int(payload, "question_id", 0);
            int rc = question_classification_unassign(db, qid);
            if (rc == 0) { res_data = cJSON_CreateObject(); cJSON_AddNumberToObject(res_data, "question_id", qid); cJSON_AddBoolToObject(res_data, "unassigned", 1); user_id = auth_uid; success = 1; }
            else { err_code = "NOT_FOUND"; err_msg = "Khong tim thay cau hoi"; }
        }
    } else if (strcmp(req_type, REQ_QCLASS_GET) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_READ, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xem phan loai"; }
        else {
            char *out_json = NULL;
            int rc = question_classification_get(db, get_json_int(payload, "question_id", 0), &out_json);
            if (rc == 0 && out_json) { res_data = cJSON_Parse(out_json); user_id = auth_uid; success = (res_data != NULL); }
            else { err_code = "NOT_FOUND"; err_msg = "Khong tim thay cau hoi"; }
            free(out_json);
        }
    } else if (strcmp(req_type, REQ_QCLASS_LIST) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_CLASSIFICATION_READ, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen loc cau hoi"; }
        else {
            char *out_json = NULL;
            int rc = question_classification_list(
                db,
                get_json_int(payload, "subject_id", 0),
                get_json_int(payload, "chapter_id", 0),
                get_json_int(payload, "lesson_id", 0),
                get_json_int(payload, "topic_id", 0),
                get_json_str(payload, "difficulty"),
                get_json_int(payload, "limit", 20),
                get_json_int(payload, "offset", 0),
                &out_json);
            if (rc == 0 && out_json) { res_data = cJSON_Parse(out_json); user_id = auth_uid; success = (res_data != NULL); }
            else { err_code = "INVALID_PAYLOAD"; err_msg = "Bo loc phan loai khong hop le"; }
            free(out_json);
        }
    } else if (strcmp(req_type, REQ_QCLASS_UNASSIGNED) == 0) {
        int auth_uid = 0;
        int auth_rc = rbac_authorize(db, request_session_token(req), RBAC_ACTION_QUESTION_VIEW_UNASSIGNED, &auth_uid);
        if (auth_rc != RBAC_PERMITTED) { err_code = map_rbac_err(auth_rc); err_msg = "Khong du quyen xem cau hoi chua phan loai"; }
        else {
            char *out_json = NULL;
            int rc = question_classification_list_unassigned(db, get_json_int(payload, "limit", 20), get_json_int(payload, "offset", 0), &out_json);
            if (rc == 0 && out_json) { res_data = cJSON_Parse(out_json); user_id = auth_uid; success = (res_data != NULL); }
            else { err_code = "DATABASE_ERROR"; err_msg = "Khong the tai cau hoi chua phan loai"; }
            free(out_json);
        }
    } else if (strcmp(req_type, REQ_LOG_LIST) == 0) {
        if (!is_admin_or_room_owner(db, user_id, 0)) {
            err_code = "FORBIDDEN";
            err_msg = "Chi ADMIN moi co quyen xem nhat ky hoat dong";
        } else {
            int limit = get_json_int(payload, "limit", 50);
            int offset = get_json_int(payload, "offset", 0);
            int filter_uid = get_json_int(payload, "user_id", 0);
            const char *filter_act = get_json_str(payload, "action");
            if (limit <= 0 || limit > 200) limit = 50;
            if (offset < 0) offset = 0;

            res_data = cJSON_CreateObject();
            cJSON *logs_arr = cJSON_CreateArray();
            sqlite3_stmt *sl = NULL;
            const char *sql_log =
                "SELECT l.id, l.user_id, COALESCE(u.username, ''), l.action, l.created_at "
                "FROM activity_logs l "
                "LEFT JOIN users u ON u.id = l.user_id "
                "WHERE (?1 <= 0 OR l.user_id = ?1) "
                "  AND (?2 IS NULL OR l.action = ?2) "
                "ORDER BY l.id DESC LIMIT ?3 OFFSET ?4;";
            if (sqlite3_prepare_v2(db, sql_log, -1, &sl, NULL) == SQLITE_OK) {
                sqlite3_bind_int(sl, 1, filter_uid);
                if (filter_act && *filter_act) sqlite3_bind_text(sl, 2, filter_act, -1, SQLITE_TRANSIENT);
                else sqlite3_bind_null(sl, 2);
                sqlite3_bind_int(sl, 3, limit);
                sqlite3_bind_int(sl, 4, offset);
                while (sqlite3_step(sl) == SQLITE_ROW) {
                    cJSON *item = cJSON_CreateObject();
                    cJSON_AddNumberToObject(item, "id", sqlite3_column_int(sl, 0));
                    if (sqlite3_column_type(sl, 1) == SQLITE_NULL) cJSON_AddNullToObject(item, "user_id");
                    else cJSON_AddNumberToObject(item, "user_id", sqlite3_column_int(sl, 1));
                    const char *un = (const char *)sqlite3_column_text(sl, 2);
                    const char *act = (const char *)sqlite3_column_text(sl, 3);
                    const char *ts_str = (const char *)sqlite3_column_text(sl, 4);
                    cJSON_AddStringToObject(item, "username", un ? un : "");
                    cJSON_AddStringToObject(item, "action", act ? act : "");
                    cJSON_AddStringToObject(item, "created_at", ts_str ? ts_str : "");
                    cJSON_AddItemToArray(logs_arr, item);
                }
                sqlite3_finalize(sl);
                cJSON_AddItemToObject(res_data, "logs", logs_arr);
                cJSON_AddNumberToObject(res_data, "limit", limit);
                cJSON_AddNumberToObject(res_data, "offset", offset);
                success = 1;
            } else {
                cJSON_Delete(res_data);
                res_data = NULL;
                err_code = "DATABASE_ERROR";
                err_msg = "Khong the truy van nhat ky hoat dong";
            }
        }
    } else {
        err_code = "UNKNOWN_REQUEST";
        err_msg = "Loai request chua duoc ho tro";
    }

    if (success) {
        logger_log(db, user_id, req_type);
    }
    send_protocol_response(client_fd, res_type, rid, success, res_data, err_code, err_msg);
    cJSON_Delete(req);
}
