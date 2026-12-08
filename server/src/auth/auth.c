#include "auth.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#include <sys/random.h>
#include <argon2.h>
#include <sqlite3.h>

#define ARGON2_T_COST       2
#define ARGON2_M_COST       65536
#define ARGON2_PARALLELISM  1
#define ARGON2_SALT_LEN     16
#define ARGON2_HASH_LEN     32
#define ARGON2_ENCODED_LEN  128

static void secure_clean_memory(void *v, size_t n)
{
    volatile unsigned char *p = (volatile unsigned char *)v;
    while (n--) {
        *p++ = 0;
    }
}

static int generate_salt(uint8_t *salt, size_t salt_len)
{
    size_t total = 0;
    while (total < salt_len) {
        ssize_t ret = getrandom(salt + total, salt_len - total, 0);
        if (ret < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        total += (size_t)ret;
    }

    if (total == salt_len) {
        return 0;
    }

    /* Fallback sang /dev/urandom neu getrandom gap loi */
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) {
        return -1;
    }
    size_t read_bytes = fread(salt, 1, salt_len, f);
    fclose(f);
    return (read_bytes == salt_len) ? 0 : -1;
}

static int is_valid_username(const char *username)
{
    if (username == NULL) {
        return 0;
    }

    size_t len = strlen(username);
    if (len < 3 || len > 32) {
        return 0;
    }

    for (size_t i = 0; i < len; i++) {
        char c = username[i];
        if (!((c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') ||
              (c == '_'))) {
            return 0;
        }
    }

    return 1;
}

static int is_valid_password(const char *password)
{
    if (password == NULL) {
        return 0;
    }

    size_t len = strlen(password);
    if (len < 8 || len > 128) {
        return 0;
    }

    return 1;
}

static int hash_password_argon2id(const char *password, char *encoded, size_t encoded_len)
{
    uint8_t salt[ARGON2_SALT_LEN];
    if (generate_salt(salt, sizeof(salt)) != 0) {
        return AUTH_ERR_HASH_FAILED;
    }

    int hash_rc = argon2id_hash_encoded(
        ARGON2_T_COST,
        ARGON2_M_COST,
        ARGON2_PARALLELISM,
        password,
        strlen(password),
        salt,
        sizeof(salt),
        ARGON2_HASH_LEN,
        encoded,
        encoded_len
    );

    secure_clean_memory(salt, sizeof(salt));

    if (hash_rc != ARGON2_OK) {
        secure_clean_memory(encoded, encoded_len);
        return AUTH_ERR_HASH_FAILED;
    }

    return AUTH_SUCCESS;
}

int auth_register(sqlite3 *db, const char *username, const char *password)
{
    /* 1. Kiem tra tham so dau vao */
    if (db == NULL || !is_valid_username(username) || !is_valid_password(password)) {
        return AUTH_ERR_INVALID_PARAM;
    }

    /* 2-3. Sinh salt va bam mat khau bang Argon2id */
    char encoded[ARGON2_ENCODED_LEN];
    int hash_rc = hash_password_argon2id(password, encoded, sizeof(encoded));
    if (hash_rc != AUTH_SUCCESS) {
        return hash_rc;
    }

    /* 4. Luu tai khoan vao SQLite bang prepared statement */
    const char *sql = "INSERT INTO users (username, password_hash) VALUES (?, ?);";
    sqlite3_stmt *stmt = NULL;

    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK || stmt == NULL) {
        secure_clean_memory(encoded, sizeof(encoded));
        return AUTH_ERR_DATABASE;
    }

    rc = sqlite3_bind_text(stmt, 1, username, -1, SQLITE_STATIC);
    if (rc != SQLITE_OK) {
        sqlite3_finalize(stmt);
        secure_clean_memory(encoded, sizeof(encoded));
        return AUTH_ERR_DATABASE;
    }

    rc = sqlite3_bind_text(stmt, 2, encoded, -1, SQLITE_TRANSIENT);
    if (rc != SQLITE_OK) {
        sqlite3_finalize(stmt);
        secure_clean_memory(encoded, sizeof(encoded));
        return AUTH_ERR_DATABASE;
    }

    int step_rc = sqlite3_step(stmt);
    int ext_rc = (step_rc != SQLITE_DONE) ? sqlite3_extended_errcode(db) : SQLITE_OK;
    int fin_rc = sqlite3_finalize(stmt);
    secure_clean_memory(encoded, sizeof(encoded));

    if (step_rc == SQLITE_DONE && fin_rc == SQLITE_OK) {
        return AUTH_SUCCESS;
    }

    if (ext_rc == SQLITE_CONSTRAINT_UNIQUE) {
        return AUTH_ERR_USER_EXISTS;
    }

    return AUTH_ERR_DATABASE;
}

int auth_login(sqlite3 *db, const char *username, const char *password)
{
    /* 1. Kiem tra tham so dau vao */
    if (db == NULL || !is_valid_username(username) || !is_valid_password(password)) {
        return AUTH_ERR_INVALID_PARAM;
    }

    /* 2. Chuan bi cau truy van lay thong tin tai khoan */
    const char *sql = "SELECT id, password_hash FROM users WHERE username = ?;";
    sqlite3_stmt *stmt = NULL;

    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK || stmt == NULL) {
        return AUTH_ERR_DATABASE;
    }

    rc = sqlite3_bind_text(stmt, 1, username, -1, SQLITE_STATIC);
    if (rc != SQLITE_OK) {
        sqlite3_finalize(stmt);
        return AUTH_ERR_DATABASE;
    }

    int step_rc = sqlite3_step(stmt);

    if (step_rc == SQLITE_DONE) {
        /* Khong tim thay username trong CSDL */
        sqlite3_finalize(stmt);
        return AUTH_ERR_INVALID_CREDENTIALS;
    }

    if (step_rc != SQLITE_ROW) {
        /* Loi truy van database */
        sqlite3_finalize(stmt);
        return AUTH_ERR_DATABASE;
    }

    /* 3. Doc id va password_hash */
    sqlite3_int64 raw_id = sqlite3_column_int64(stmt, 0);
    const unsigned char *hash_text = sqlite3_column_text(stmt, 1);
    int hash_bytes = sqlite3_column_bytes(stmt, 1);

    if (raw_id <= 0 || raw_id > INT_MAX) {
        sqlite3_finalize(stmt);
        return AUTH_ERR_DATABASE;
    }

    int user_id = (int)raw_id;

    /* Kiem tra tinh hop le cua chuoi hash (khong NULL, khong rong, khong vuot qua 255 byte) */
    if (hash_text == NULL || hash_bytes <= 0 || hash_bytes > 255) {
        sqlite3_finalize(stmt);
        return AUTH_ERR_HASH_FAILED;
    }

    /* Sao chep hash sang bo dem an toan truoc khi finalize statement */
    char hash_copy[256];
    memcpy(hash_copy, hash_text, (size_t)hash_bytes);
    hash_copy[hash_bytes] = '\0';

    int fin_rc = sqlite3_finalize(stmt);
    if (fin_rc != SQLITE_OK) {
        secure_clean_memory(hash_copy, sizeof(hash_copy));
        return AUTH_ERR_DATABASE;
    }

    /* 4. Xac minh mat khau voi Argon2id */
    int verify_rc = argon2id_verify(hash_copy, password, strlen(password));
    secure_clean_memory(hash_copy, sizeof(hash_copy));

    if (verify_rc == ARGON2_OK) {
        return user_id;
    }

    if (verify_rc == ARGON2_VERIFY_MISMATCH) {
        return AUTH_ERR_INVALID_CREDENTIALS;
    }

    return AUTH_ERR_HASH_FAILED;
}

static int verify_user_password_by_id(sqlite3 *db, int user_id, const char *password)
{
    const char *sql = "SELECT password_hash FROM users WHERE id = ?;";
    sqlite3_stmt *stmt = NULL;

    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK || stmt == NULL) {
        return AUTH_ERR_DATABASE;
    }

    if (sqlite3_bind_int(stmt, 1, user_id) != SQLITE_OK) {
        sqlite3_finalize(stmt);
        return AUTH_ERR_DATABASE;
    }

    int step_rc = sqlite3_step(stmt);
    if (step_rc == SQLITE_DONE) {
        sqlite3_finalize(stmt);
        return AUTH_ERR_INVALID_CREDENTIALS;
    }
    if (step_rc != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return AUTH_ERR_DATABASE;
    }

    const unsigned char *hash_text = sqlite3_column_text(stmt, 0);
    int hash_bytes = sqlite3_column_bytes(stmt, 0);
    if (hash_text == NULL || hash_bytes <= 0 || hash_bytes > 255) {
        sqlite3_finalize(stmt);
        return AUTH_ERR_HASH_FAILED;
    }

    char hash_copy[256];
    memcpy(hash_copy, hash_text, (size_t)hash_bytes);
    hash_copy[hash_bytes] = '\0';

    if (sqlite3_finalize(stmt) != SQLITE_OK) {
        secure_clean_memory(hash_copy, sizeof(hash_copy));
        return AUTH_ERR_DATABASE;
    }

    int verify_rc = argon2id_verify(hash_copy, password, strlen(password));
    secure_clean_memory(hash_copy, sizeof(hash_copy));

    if (verify_rc == ARGON2_OK) {
        return AUTH_SUCCESS;
    }
    if (verify_rc == ARGON2_VERIFY_MISMATCH) {
        return AUTH_ERR_INVALID_CREDENTIALS;
    }

    return AUTH_ERR_HASH_FAILED;
}

int auth_update(sqlite3 *db, int user_id,
                const char *new_username,
                const char *current_password,
                const char *new_password)
{
    /* 1. Kiem tra tham so dau vao */
    if (db == NULL || user_id <= 0) {
        return AUTH_ERR_INVALID_PARAM;
    }
    if (new_username == NULL && new_password == NULL) {
        return AUTH_ERR_INVALID_PARAM;
    }
    if (new_username != NULL && !is_valid_username(new_username)) {
        return AUTH_ERR_INVALID_PARAM;
    }
    if (new_password != NULL &&
        (!is_valid_password(new_password) || !is_valid_password(current_password))) {
        return AUTH_ERR_INVALID_PARAM;
    }

    /* 2. Neu doi mat khau, bat buoc xac minh mat khau hien tai */
    char encoded[ARGON2_ENCODED_LEN];
    memset(encoded, 0, sizeof(encoded));

    if (new_password != NULL) {
        int verify_rc = verify_user_password_by_id(db, user_id, current_password);
        if (verify_rc != AUTH_SUCCESS) {
            return verify_rc;
        }

        int hash_rc = hash_password_argon2id(new_password, encoded, sizeof(encoded));
        if (hash_rc != AUTH_SUCCESS) {
            return hash_rc;
        }
    }

    /* 3. Cap nhat DB bang prepared statement */
    const char *sql = NULL;
    if (new_username != NULL && new_password != NULL) {
        sql = "UPDATE users SET username = ?, password_hash = ? WHERE id = ?;";
    } else if (new_username != NULL) {
        sql = "UPDATE users SET username = ? WHERE id = ?;";
    } else {
        sql = "UPDATE users SET password_hash = ? WHERE id = ?;";
    }

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK || stmt == NULL) {
        secure_clean_memory(encoded, sizeof(encoded));
        return AUTH_ERR_DATABASE;
    }

    int bind_rc = SQLITE_OK;
    if (new_username != NULL && new_password != NULL) {
        bind_rc = sqlite3_bind_text(stmt, 1, new_username, -1, SQLITE_STATIC);
        if (bind_rc == SQLITE_OK) {
            bind_rc = sqlite3_bind_text(stmt, 2, encoded, -1, SQLITE_TRANSIENT);
        }
        if (bind_rc == SQLITE_OK) {
            bind_rc = sqlite3_bind_int(stmt, 3, user_id);
        }
    } else if (new_username != NULL) {
        bind_rc = sqlite3_bind_text(stmt, 1, new_username, -1, SQLITE_STATIC);
        if (bind_rc == SQLITE_OK) {
            bind_rc = sqlite3_bind_int(stmt, 2, user_id);
        }
    } else {
        bind_rc = sqlite3_bind_text(stmt, 1, encoded, -1, SQLITE_TRANSIENT);
        if (bind_rc == SQLITE_OK) {
            bind_rc = sqlite3_bind_int(stmt, 2, user_id);
        }
    }

    if (bind_rc != SQLITE_OK) {
        sqlite3_finalize(stmt);
        secure_clean_memory(encoded, sizeof(encoded));
        return AUTH_ERR_DATABASE;
    }

    int step_rc = sqlite3_step(stmt);
    int ext_rc = (step_rc != SQLITE_DONE) ? sqlite3_extended_errcode(db) : SQLITE_OK;
    int fin_rc = sqlite3_finalize(stmt);
    secure_clean_memory(encoded, sizeof(encoded));

    if (step_rc == SQLITE_DONE && fin_rc == SQLITE_OK) {
        if (sqlite3_changes(db) == 0) {
            return AUTH_ERR_INVALID_CREDENTIALS;
        }
        return AUTH_SUCCESS;
    }

    if (ext_rc == SQLITE_CONSTRAINT_UNIQUE) {
        return AUTH_ERR_USER_EXISTS;
    }

    return AUTH_ERR_DATABASE;
}

