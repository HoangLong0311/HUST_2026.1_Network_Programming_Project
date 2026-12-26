#include "logger.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/**
 * @function log_payload: Tạo header kiểm thử và ghi một payload vào logger.
 * @param logger: Logger đích.
 * @param type: Loại thông điệp dùng kiểm tra che token.
 * @param payload: Nội dung cần ghi.
 * @param length: Số byte payload.
 * @return: Không có.
 */
static void log_payload(struct logger *logger, uint8_t type,
                        const void *payload, size_t length)
{
    struct message_header header = {
        PROTOCOL_MAGIC, PROTOCOL_VERSION, type, 5U, (uint32_t)length, 0U
    };
    logger_message(logger, "RECV", &header, payload);
}

/**
 * @function main: Kiểm tra che token và escape payload trong log.
 * @return: 0 khi các kiểm tra hoàn tất; assertion dừng tiến trình nếu phát hiện sai lệch.
 */
int main(void)
{
    static const char malformed[] = "SECRET_MALFORMED";
    static const char reconnect[] = "P001|SECRET_RECONNECT";
    static const char connect_result[] = "OK|P001|SECRET_CONNECT";
    static const char reconnect_result[] = "OK|P001|SECRET_RESULT";
    static const char ordinary[] = "R001|A001|150000";
    static const char escaped[] = "line\nquote\"backslash\\";
    char result[8192];
    size_t size;
    unsigned int count = 0;
    char *cursor;
    struct logger logger = {0};

    logger.file = tmpfile();
    assert(logger.file != NULL);
    logger.component = "TEST";

    /* Che toàn bộ thông tin xác thực, kể cả payload lỗi không có dấu '|'. */
    log_payload(&logger, MSG_RECONNECT, malformed, sizeof(malformed) - 1U);
    log_payload(&logger, MSG_RECONNECT, reconnect, sizeof(reconnect) - 1U);
    log_payload(&logger, MSG_CONNECT_RESULT, connect_result,
                sizeof(connect_result) - 1U);
    log_payload(&logger, MSG_RECONNECT_RESULT, reconnect_result,
                sizeof(reconnect_result) - 1U);
    log_payload(&logger, MSG_PLACE_BID, ordinary, sizeof(ordinary) - 1U);
    logger_event(&logger, "INFO", escaped);

    assert(fflush(logger.file) == 0);
    rewind(logger.file);
    size = fread(result, 1U, sizeof(result) - 1U, logger.file);
    assert(!ferror(logger.file));
    result[size] = '\0';
    assert(strstr(result, "SECRET_") == NULL);
    assert(strstr(result, ordinary) != NULL);
    assert(strstr(result, "line\\nquote\\\"backslash\\\\") != NULL);
    cursor = result;
    while ((cursor = strstr(cursor, "<REDACTED>")) != NULL) {
        count++;
        cursor += strlen("<REDACTED>");
    }
    assert(count == 4U);
    logger_close(&logger);
    puts("logger tests passed");
    return 0;
}
