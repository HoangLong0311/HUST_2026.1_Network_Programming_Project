#include "logger.h"

#include <inttypes.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/**
 * @function message_type_name: Ánh xạ mã message giao thức sang tên log dễ đọc.
 * @param type: Mã loại message.
 * @return: Chuỗi tên tĩnh tương ứng hoặc UNKNOWN nếu chưa được liệt kê.
 */
static const char *message_type_name(uint8_t type)
{
    /* Tên symbolic giúp đọc log nhanh; mã số vẫn được ghi riêng để chẩn đoán. */
    switch (type) {
    case MSG_CONNECT: return "CONNECT";
    case MSG_CONNECT_RESULT: return "CONNECT_RESULT";
    case MSG_RECONNECT: return "RECONNECT";
    case MSG_RECONNECT_RESULT: return "RECONNECT_RESULT";
    case MSG_LIST_ROOMS: return "LIST_ROOMS";
    case MSG_ROOM_LIST: return "ROOM_LIST";
    case MSG_CREATE_ROOM: return "CREATE_ROOM";
    case MSG_CREATE_ROOM_RESULT: return "CREATE_ROOM_RESULT";
    case MSG_PLACE_BID: return "PLACE_BID";
    case MSG_BID_RESULT: return "BID_RESULT";
    case MSG_BID_UPDATE: return "BID_UPDATE";
    case MSG_TIME_UPDATE: return "TIME_UPDATE";
    case MSG_TIME_WARNING: return "TIME_WARNING";
    case MSG_AUCTION_RESULT: return "AUCTION_RESULT";
    case MSG_ERROR: return "ERROR";
    default: return "UNKNOWN";
    }
}

/**
 * @function write_timestamp: Ghi timestamp hiện tại theo định dạng ISO-like.
 * @param file: Luồng log đích.
 * @return: Không có.
 */
static void write_timestamp(FILE *file)
{
    time_t now = time(NULL);
    struct tm local_time;
    char timestamp[32];

    /* Nếu không định dạng được giờ địa phương, vẫn ghi event với thời gian rõ lỗi. */
    if (localtime_r(&now, &local_time) == NULL ||
        strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%S%z",
                 &local_time) == 0) {
        (void)fprintf(file, "time=unknown");
        return;
    }
    (void)fprintf(file, "time=%s", timestamp);
}

/**
 * @function payload_is_token_message: Xác định message chứa thông tin xác thực nhạy cảm.
 * @param type: Mã loại message.
 * @return: Khác 0 nếu payload cần che khỏi log, ngược lại 0.
 */
static int payload_is_token_message(uint8_t type)
{
    /* Payload của các message này có thể chứa bearer token nên phải che toàn bộ. */
    return type == MSG_RECONNECT || type == MSG_RECONNECT_RESULT ||
           type == MSG_CONNECT_RESULT;
}

/**
 * @function write_escaped_payload: Ghi payload đã escape ký tự điều khiển hoặc che token.
 * @param file: Luồng log đích.
 * @param header: Header dùng lấy loại message và độ dài payload.
 * @param payload: Dữ liệu cần ghi.
 * @return: Không có.
 */
static void write_escaped_payload(FILE *file, const struct message_header *header,
                                  const uint8_t *payload)
{
    uint32_t index;
    int redact_token = payload_is_token_message(header->type);
    (void)fputc('"', file);
    /* Không ghi thông tin xác thực ra log kể cả khi payload bị sai định dạng. */
    if (redact_token) {
        (void)fputs("<REDACTED>\"", file);
        return;
    }
    for (index = 0; index < header->payload_length; index++) {
        uint8_t byte = payload[index];

        /* Escape dấu quote, slash và byte điều khiển để mỗi event luôn là một dòng. */
        if (byte == '\\' || byte == '"') {
            (void)fprintf(file, "\\%c", byte);
        } else if (byte == '\n') {
            (void)fputs("\\n", file);
        } else if (byte == '\r') {
            (void)fputs("\\r", file);
        } else if (byte >= 0x20U && byte <= 0x7eU) {
            (void)fputc(byte, file);
        } else {
            (void)fprintf(file, "\\x%02x", byte);
        }
    }
    (void)fputc('"', file);
}

/**
 * @function logger_open: Mở file log dạng append và gắn tên component.
 * @param logger: Logger cần khởi tạo.
 * @param path: Đường dẫn file log.
 * @param component: Tên thành phần ghi log.
 * @return: 0 nếu mở thành công, -1 nếu tham số hoặc fopen lỗi.
 */
int logger_open(struct logger *logger, const char *path, const char *component)
{
    if (logger == NULL || path == NULL || component == NULL) {
        return -1;
    }
    /* Append giữ lịch sử giữa các lần chạy, thay vì ghi đè log cũ. */
    logger->file = fopen(path, "a");
    if (logger->file == NULL) {
        return -1;
    }
    logger->component = component;
    (void)setvbuf(logger->file, NULL, _IOLBF, 0);
    return 0;
}

/**
 * @function logger_close: Đóng file log và xóa con trỏ luồng đang giữ.
 * @param logger: Logger cần đóng.
 * @return: Không có.
 */
void logger_close(struct logger *logger)
{
    /* Đặt file về NULL sau close để thao tác dọn dẹp lặp lại an toàn. */
    if (logger != NULL && logger->file != NULL) {
        (void)fclose(logger->file);
        logger->file = NULL;
    }
}

/**
 * @function logger_message: Ghi metadata và payload của message theo một dòng.
 * @param logger: Logger đích.
 * @param direction: Chiều SEND/RECV.
 * @param header: Header message.
 * @param payload: Payload; NULL chỉ hợp lệ khi độ dài bằng 0.
 * @return: Không có; bỏ qua khi logger/tham số chưa sẵn sàng.
 */
void logger_message(struct logger *logger, const char *direction,
                    const struct message_header *header,
                    const void *payload)
{
    /* Bỏ qua lời gọi thiếu logger/header; payload NULL chỉ hợp lệ nếu độ dài 0. */
    if (logger == NULL || logger->file == NULL || direction == NULL ||
        header == NULL || (header->payload_length > 0 && payload == NULL)) {
        return;
    }
    write_timestamp(logger->file);
    (void)fprintf(logger->file,
                  " pid=%ld component=%s direction=%s type=%s(0x%02x)"
                  " request_id=%" PRIu32 " payload_len=%" PRIu32 " payload=",
                  (long)getpid(), logger->component, direction,
                  message_type_name(header->type), header->type,
                  header->request_id, header->payload_length);
    /* Payload rỗng vẫn được ghi thành chuỗi rõ ràng; dữ liệu khác được escape/che. */
    if (header->payload_length == 0) {
        (void)fputs("\"\"", logger->file);
    } else {
        write_escaped_payload(logger->file, header, payload);
    }
    (void)fputc('\n', logger->file);
}

/**
 * @function logger_event: Ghi sự kiện nội bộ đã escape vào file log.
 * @param logger: Logger đích.
 * @param level: Mức sự kiện.
 * @param message: Nội dung sự kiện.
 * @return: Không có; bỏ qua khi logger hoặc tham số chưa sẵn sàng.
 */
void logger_event(struct logger *logger, const char *level, const char *message)
{
    /* Event nội bộ dùng cùng bộ escape với payload để log không bị chèn dòng. */
    if (logger == NULL || logger->file == NULL || level == NULL ||
        message == NULL) {
        return;
    }
    write_timestamp(logger->file);
    (void)fprintf(logger->file, " pid=%ld component=%s level=%s event=",
                  (long)getpid(), logger->component, level);
    write_escaped_payload(logger->file,
                          &(struct message_header){.payload_length =
                                                       (uint32_t)strlen(message)},
                          (const uint8_t *)message);
    (void)fputc('\n', logger->file);
}
