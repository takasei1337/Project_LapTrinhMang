
#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stdint.h>

/* Cong TCP mac dinh cua server */
#define SERVER_PORT 8080

/* So byte chua do dai JSON o dau moi message */
#define MESSAGE_HEADER_SIZE 4

/* Kich thuoc JSON toi da: 1 MiB */
#define MAX_MESSAGE_SIZE (1024U * 1024U)

/*
 * Dinh dang message:
 * [4 byte do dai][JSON payload]
 *
 * Do dai duoc ma hoa theo network byte order.
 * JSON payload su dung UTF-8.
 *
 * Request:
 * {
 *   "type": "AUTH_LOGIN",
 *   "request_id": "req_001",
 *   "payload": {}
 * }
 *
 * Response:
 * {
 *   "type": "AUTH_LOGIN_RESULT",
 *   "request_id": "req_001",
 *   "success": true,
 *   "data": {},
 *   "error": null
 * }
 */


/* Authentication - The Anh */
#define REQ_AUTH_REGISTER     "AUTH_REGISTER"
#define REQ_AUTH_LOGIN        "AUTH_LOGIN"
#define REQ_AUTH_LOGOUT       "AUTH_LOGOUT"
#define REQ_AUTH_PROFILE      "AUTH_PROFILE"
#define REQ_AUTH_UPDATE       "AUTH_UPDATE"

/* Practice & Questions - The Anh */
#define REQ_PRACTICE_START    "PRACTICE_START"
#define REQ_PRACTICE_SUBMIT   "PRACTICE_SUBMIT"
#define REQ_QUESTION_LIST     "QUESTION_LIST"
#define REQ_QUESTION_CREATE   "QUESTION_CREATE"
#define REQ_QUESTION_DETAIL   "QUESTION_DETAIL"
#define REQ_QUESTION_UPDATE   "QUESTION_UPDATE"
#define REQ_QUESTION_DELETE   "QUESTION_DELETE"

#define REQ_SUBJECT_CREATE    "SUBJECT_CREATE"
#define REQ_SUBJECT_LIST      "SUBJECT_LIST"
#define REQ_SUBJECT_GET       "SUBJECT_GET"
#define REQ_SUBJECT_UPDATE    "SUBJECT_UPDATE"
#define REQ_SUBJECT_DELETE    "SUBJECT_DELETE"

#define REQ_CHAPTER_CREATE    "CHAPTER_CREATE"
#define REQ_CHAPTER_LIST      "CHAPTER_LIST"
#define REQ_CHAPTER_GET       "CHAPTER_GET"
#define REQ_CHAPTER_UPDATE    "CHAPTER_UPDATE"
#define REQ_CHAPTER_DELETE    "CHAPTER_DELETE"

#define REQ_LESSON_CREATE     "LESSON_CREATE"
#define REQ_LESSON_LIST       "LESSON_LIST"
#define REQ_LESSON_GET        "LESSON_GET"
#define REQ_LESSON_UPDATE     "LESSON_UPDATE"
#define REQ_LESSON_DELETE     "LESSON_DELETE"

#define REQ_TOPIC_CREATE      "TOPIC_CREATE"
#define REQ_TOPIC_LIST        "TOPIC_LIST"
#define REQ_TOPIC_GET         "TOPIC_GET"
#define REQ_TOPIC_UPDATE      "TOPIC_UPDATE"
#define REQ_TOPIC_DELETE      "TOPIC_DELETE"

#define REQ_QCLASS_ASSIGN     "QUESTION_CLASS_ASSIGN"
#define REQ_QCLASS_UNASSIGN   "QUESTION_CLASS_UNASSIGN"
#define REQ_QCLASS_GET        "QUESTION_CLASS_GET"
#define REQ_QCLASS_LIST       "QUESTION_CLASS_LIST"
#define REQ_QCLASS_UNASSIGNED "QUESTION_CLASS_UNASSIGNED"

#define REQ_LOG_LIST          "LOG_LIST"

/* Room - Tuan Anh */
#define REQ_ROOM_CREATE       "ROOM_CREATE"
#define REQ_ROOM_LIST         "ROOM_LIST"
#define REQ_ROOM_JOIN         "ROOM_JOIN"
#define REQ_ROOM_START        "ROOM_START"
#define REQ_ROOM_FINISH       "ROOM_FINISH"

/* Exam & Results - Cong Minh */
#define REQ_EXAM_START        "EXAM_START"
#define REQ_EXAM_ANSWER       "EXAM_ANSWER"
#define REQ_EXAM_SUBMIT       "EXAM_SUBMIT"
#define REQ_EXAM_RESULT       "EXAM_RESULT"
#define REQ_EXAM_HISTORY      "EXAM_HISTORY"
#define REQ_EXAM_REVIEW       "EXAM_REVIEW"
#define REQ_ROOM_RESULT       "ROOM_RESULT"

#endif
