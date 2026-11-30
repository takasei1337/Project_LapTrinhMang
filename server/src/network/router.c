#define _POSIX_C_SOURCE 200809L

#include "router.h"
#include "protocol.h"
#include "room.h"
#include "exam.h"
#include "auth.h"
#include "tcp_server.h"

#include <cjson/cJSON.h>
#include <ctype.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/*
 * Module Router - Tuan Anh
 * Dinh tuyen cac yeu cau tu client den dung module nghiep vu
 * va dong goi response JSON theo chuan docs/protocol.md.
 */

/* Kiem tra loai request co nam trong danh sach hop le khong */
static int is_known_request(const char *type)
{
    if (!type) return 0;
    const char *known[] = {
        REQ_AUTH_REGISTER, REQ_AUTH_LOGIN, REQ_AUTH_LOGOUT, REQ_AUTH_PROFILE, REQ_AUTH_UPDATE,
        REQ_PRACTICE_START, REQ_PRACTICE_SUBMIT, REQ_QUESTION_LIST,
        REQ_ROOM_CREATE, REQ_ROOM_LIST, REQ_ROOM_JOIN,
        REQ_EXAM_START, REQ_EXAM_ANSWER, REQ_EXAM_SUBMIT, REQ_EXAM_RESULT, REQ_EXAM_HISTORY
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
    if (cJSON_IsNumber(item)) {
        return item->valueint;
    }
    return default_val;
}

/* Xac thuc session token cua request va lay user_id tuong ung */
static int authenticate_session(sqlite3 *db, cJSON *req, int *out_user_id)
{
    if (!db || !req || !out_user_id) return 0;

    cJSON *tok_item = cJSON_GetObjectItemCaseSensitive(req, "session_token");
    if (!cJSON_IsString(tok_item) || !tok_item->valuestring || !tok_item->valuestring[0]) {
        return 0;
    }

    /* Tinh ma bam SHA-256 cua session token */
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256((const unsigned char *)tok_item->valuestring, strlen(tok_item->valuestring), digest);

    char hex[SHA256_DIGEST_LENGTH * 2 + 1];
    for (size_t i = 0; i < SHA256_DIGEST_LENGTH; i++) {
        snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }

    /* Kiem tra phien con hieu luc va chua bi thu hoi */
    sqlite3_stmt *stmt = NULL;
    const char *sql = "SELECT user_id FROM sessions "
                      "WHERE token_hash = ? AND revoked_at IS NULL "
                      "AND datetime(expires_at) > datetime('now');";

    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        return 0;
    }

    sqlite3_bind_text(stmt, 1, hex, -1, SQLITE_TRANSIENT);
    int ok = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        *out_user_id = sqlite3_column_int(stmt, 0);
        ok = 1;
    }
    sqlite3_finalize(stmt);
    return ok;
}

/* Tao token ngau nhien va luu phien dang nhap moi vao CSDL */
static char *create_user_session(sqlite3 *db, int user_id)
{
    unsigned char rand_bytes[32];
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        if (fread(rand_bytes, 1, sizeof(rand_bytes), f) != sizeof(rand_bytes)) {
            for (size_t i = 0; i < sizeof(rand_bytes); i++) {
                rand_bytes[i] = (unsigned char)(rand() % 256);
            }
        }
        fclose(f);
    } else {
        for (size_t i = 0; i < sizeof(rand_bytes); i++) {
            rand_bytes[i] = (unsigned char)(rand() % 256);
        }
    }

    char *token = malloc(65);
    if (!token) return NULL;
    for (size_t i = 0; i < sizeof(rand_bytes); i++) {
        snprintf(token + i * 2, 3, "%02x", rand_bytes[i]);
    }

    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256((const unsigned char *)token, strlen(token), digest);
    char hex[SHA256_DIGEST_LENGTH * 2 + 1];
    for (size_t i = 0; i < SHA256_DIGEST_LENGTH; i++) {
        snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }

    sqlite3_stmt *stmt = NULL;
    const char *sql = "INSERT INTO sessions (user_id, token_hash, expires_at) "
                      "VALUES (?, ?, datetime('now', '+24 hours'));";

    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        free(token);
        return NULL;
    }

    sqlite3_bind_int(stmt, 1, user_id);
    sqlite3_bind_text(stmt, 2, hex, -1, SQLITE_TRANSIENT);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);

    if (rc != SQLITE_DONE) {
        free(token);
        return NULL;
    }

    return token;
}

/* Thu hoi session token khi dang xuat */
static void revoke_user_session(sqlite3 *db, cJSON *req)
{
    cJSON *tok_item = cJSON_GetObjectItemCaseSensitive(req, "session_token");
    if (!cJSON_IsString(tok_item) || !tok_item->valuestring) return;

    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256((const unsigned char *)tok_item->valuestring, strlen(tok_item->valuestring), digest);
    char hex[SHA256_DIGEST_LENGTH * 2 + 1];
    for (size_t i = 0; i < SHA256_DIGEST_LENGTH; i++) {
        snprintf(hex + i * 2, 3, "%02x", digest[i]);
    }

    sqlite3_stmt *stmt = NULL;
    const char *sql = "UPDATE sessions SET revoked_at = CURRENT_TIMESTAMP WHERE token_hash = ?;";
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, hex, -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }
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
        if (!authenticate_session(db, req, &user_id)) {
            send_protocol_response(client_fd, res_type, rid, 0, NULL,
                                   "UNAUTHORIZED", "Chua dang nhap hoac phien da het han");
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
                char *token = create_user_session(db, uid);
                if (token) {
                    res_data = cJSON_CreateObject();
                    cJSON_AddNumberToObject(res_data, "user_id", uid);
                    cJSON_AddStringToObject(res_data, "username", user_item->valuestring);

                    /* Lay role cua nguoi dung */
                    sqlite3_stmt *st = NULL;
                    const char *role_str = "USER";
                    if (sqlite3_prepare_v2(db, "SELECT role FROM users WHERE id = ?;", -1, &st, NULL) == SQLITE_OK) {
                        sqlite3_bind_int(st, 1, uid);
                        if (sqlite3_step(st) == SQLITE_ROW) {
                            const unsigned char *r = sqlite3_column_text(st, 0);
                            if (r) role_str = (const char *)r;
                        }
                        sqlite3_finalize(st);
                    }
                    cJSON_AddStringToObject(res_data, "role", role_str);
                    cJSON_AddStringToObject(res_data, "session_token", token);
                    free(token);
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
            } else {
                err_code = "INVALID_PAYLOAD";
                err_msg = "Khong the tao tai khoan";
            }
        }
    } else if (strcmp(req_type, REQ_AUTH_LOGOUT) == 0) {
        revoke_user_session(db, req);
        res_data = cJSON_CreateObject();
        cJSON_AddBoolToObject(res_data, "logged_out", 1);
        success = 1;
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
    } else {
        err_code = "UNKNOWN_REQUEST";
        err_msg = "Loai request chua duoc ho tro";
    }

    send_protocol_response(client_fd, res_type, rid, success, res_data, err_code, err_msg);
    cJSON_Delete(req);
}
