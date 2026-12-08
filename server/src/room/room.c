#include "room.h"

#include <cjson/cJSON.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Module quan ly phong thi - Tuan Anh
 * Xu ly tao phong, danh sach phong va tham gia phong.
 */

int room_create(sqlite3 *db,
                int owner_id,
                const char *room_name,
                int question_count,
                int duration_minutes)
{
    if (!db || owner_id <= 0 || !room_name || question_count <= 0 || duration_minutes <= 0) {
        return -1;
    }

    /* Kiem tra ten phong khong duoc de trong hoac chi chua khoang trang */
    int has_non_space = 0;
    for (const unsigned char *p = (const unsigned char *)room_name; *p != '\0'; ++p) {
        if (!isspace(*p)) {
            has_non_space = 1;
            break;
        }
    }
    if (!has_non_space) {
        return -1;
    }

    /* Tao ban ghi trong bang rooms voi trang thai mac dinh WAITING */
    sqlite3_stmt *stmt = NULL;
    const char *sql_room = "INSERT INTO rooms (owner_id, name, question_count, duration_minutes, status) "
                           "VALUES (?, ?, ?, ?, 'WAITING');";

    if (sqlite3_prepare_v2(db, sql_room, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }

    sqlite3_bind_int(stmt, 1, owner_id);
    sqlite3_bind_text(stmt, 2, room_name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 3, question_count);
    sqlite3_bind_int(stmt, 4, duration_minutes);

    if (sqlite3_step(stmt) != SQLITE_DONE) {
        sqlite3_finalize(stmt);
        return -1;
    }

    int room_id = (int)sqlite3_last_insert_rowid(db);
    sqlite3_finalize(stmt);

    /* Thiet lap bo cau hoi cho phong trong bang room_questions neu co san cau hoi */
    sqlite3_stmt *q_stmt = NULL;
    const char *sql_q = "SELECT id FROM questions ORDER BY id LIMIT ?;";

    if (sqlite3_prepare_v2(db, sql_q, -1, &q_stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(q_stmt, 1, question_count);

        sqlite3_stmt *ins_stmt = NULL;
        const char *sql_ins = "INSERT OR IGNORE INTO room_questions (room_id, question_id, position) "
                              "VALUES (?, ?, ?);";

        if (sqlite3_prepare_v2(db, sql_ins, -1, &ins_stmt, NULL) == SQLITE_OK) {
            int pos = 1;
            while (sqlite3_step(q_stmt) == SQLITE_ROW) {
                int q_id = sqlite3_column_int(q_stmt, 0);
                sqlite3_bind_int(ins_stmt, 1, room_id);
                sqlite3_bind_int(ins_stmt, 2, q_id);
                sqlite3_bind_int(ins_stmt, 3, pos++);
                sqlite3_step(ins_stmt);
                sqlite3_reset(ins_stmt);
            }
            sqlite3_finalize(ins_stmt);
        }
        sqlite3_finalize(q_stmt);
    }

    return room_id;
}

int room_join(sqlite3 *db,
              int room_id,
              int user_id)
{
    if (!db || room_id <= 0 || user_id <= 0) {
        return -1;
    }

    /* Kiem tra su ton tai va trang thai cua phong */
    sqlite3_stmt *stmt = NULL;
    const char *sql_check = "SELECT status FROM rooms WHERE id = ?;";

    if (sqlite3_prepare_v2(db, sql_check, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }

    sqlite3_bind_int(stmt, 1, room_id);
    int step_rc = sqlite3_step(stmt);

    if (step_rc != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return -2; /* ROOM_NOT_FOUND */
    }

    const unsigned char *status_str = sqlite3_column_text(stmt, 0);
    int can_join = (status_str != NULL &&
                    (strcmp((const char *)status_str, "WAITING") == 0 ||
                     strcmp((const char *)status_str, "IN_PROGRESS") == 0));
    sqlite3_finalize(stmt);

    if (!can_join) {
        return -3; /* ROOM_NOT_WAITING */
    }

    /* Them thanh vien vao phong */
    const char *sql_join = "INSERT INTO room_members (room_id, user_id) VALUES (?, ?);";
    if (sqlite3_prepare_v2(db, sql_join, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }

    sqlite3_bind_int(stmt, 1, room_id);
    sqlite3_bind_int(stmt, 2, user_id);

    step_rc = sqlite3_step(stmt);
    int ext_err = sqlite3_extended_errcode(db);
    sqlite3_finalize(stmt);

    if (step_rc == SQLITE_DONE) {
        return 0; /* Thanh cong */
    }

    if (ext_err == SQLITE_CONSTRAINT_PRIMARYKEY || ext_err == SQLITE_CONSTRAINT_UNIQUE) {
        return -4; /* ALREADY_JOINED */
    }

    return -1; /* DATABASE_ERROR */
}

char *room_list(sqlite3 *db)
{
    if (!db) {
        return NULL;
    }

    cJSON *arr = cJSON_CreateArray();
    if (!arr) {
        return NULL;
    }

    sqlite3_stmt *stmt = NULL;
    const char *sql = "SELECT id, name, owner_id, question_count, duration_minutes, "
                      "       start_time, end_time, status "
                      "FROM rooms ORDER BY id DESC;";

    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        cJSON_Delete(arr);
        return NULL;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        cJSON *obj = cJSON_CreateObject();
        if (!obj) {
            continue;
        }

        cJSON_AddNumberToObject(obj, "room_id", sqlite3_column_int(stmt, 0));
        cJSON_AddStringToObject(obj, "room_name", (const char *)sqlite3_column_text(stmt, 1));
        cJSON_AddNumberToObject(obj, "owner_id", sqlite3_column_int(stmt, 2));
        cJSON_AddNumberToObject(obj, "question_count", sqlite3_column_int(stmt, 3));
        cJSON_AddNumberToObject(obj, "duration_minutes", sqlite3_column_int(stmt, 4));

        const unsigned char *start_time = sqlite3_column_text(stmt, 5);
        if (start_time != NULL) {
            cJSON_AddStringToObject(obj, "start_time", (const char *)start_time);
        } else {
            cJSON_AddNullToObject(obj, "start_time");
        }

        const unsigned char *end_time = sqlite3_column_text(stmt, 6);
        if (end_time != NULL) {
            cJSON_AddStringToObject(obj, "end_time", (const char *)end_time);
        } else {
            cJSON_AddNullToObject(obj, "end_time");
        }

        const unsigned char *status = sqlite3_column_text(stmt, 7);
        cJSON_AddStringToObject(obj, "status", status != NULL ? (const char *)status : "WAITING");

        cJSON_AddItemToArray(arr, obj);
    }

    sqlite3_finalize(stmt);

    char *json_str = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);

    return json_str;
}

int room_start(sqlite3 *db, int room_id)
{
    if (!db || room_id <= 0) {
        return -1;
    }
    sqlite3_stmt *stmt = NULL;
    const char *sql_check = "SELECT status FROM rooms WHERE id = ?;";
    if (sqlite3_prepare_v2(db, sql_check, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int(stmt, 1, room_id);
    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return -2; /* ROOM_NOT_FOUND */
    }
    const unsigned char *st = sqlite3_column_text(stmt, 0);
    int is_waiting = (st != NULL && strcmp((const char *)st, "WAITING") == 0);
    sqlite3_finalize(stmt);
    if (!is_waiting) {
        return -3; /* ROOM_NOT_WAITING */
    }

    const char *sql_upd =
        "UPDATE rooms "
        "SET status = 'IN_PROGRESS', "
        "    start_time = datetime('now'), "
        "    end_time = datetime('now', '+' || duration_minutes || ' minutes') "
        "WHERE id = ?;";
    if (sqlite3_prepare_v2(db, sql_upd, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int(stmt, 1, room_id);
    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return (rc == SQLITE_DONE) ? 0 : -1;
}

int room_finish(sqlite3 *db, int room_id)
{
    if (!db || room_id <= 0) {
        return -1;
    }
    sqlite3_stmt *stmt = NULL;
    const char *sql_check = "SELECT status FROM rooms WHERE id = ?;";
    if (sqlite3_prepare_v2(db, sql_check, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int(stmt, 1, room_id);
    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return -2; /* ROOM_NOT_FOUND */
    }
    sqlite3_finalize(stmt);

    const char *sql_upd =
        "UPDATE rooms SET status = 'FINISHED', end_time = datetime('now') WHERE id = ?;";
    if (sqlite3_prepare_v2(db, sql_upd, -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int(stmt, 1, room_id);
    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return (rc == SQLITE_DONE) ? 0 : -1;
}