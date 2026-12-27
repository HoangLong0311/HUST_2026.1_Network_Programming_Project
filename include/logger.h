/**
 * @file logger.h
 * @brief Logger append-only cho event nội bộ và frame Protocol.
 *
 * protocol.h cung cấp header message để logger ghi type, request ID và payload.
 * logger_open mở file, logger_message/logger_event ghi từng dòng, logger_close
 * đóng file. Logger sở hữu FILE* sau khi mở; caller giữ component string.
 */
#ifndef LOGGER_H
#define LOGGER_H

/* Cần message_header để ghi metadata frame theo đúng payload_length. */
#include "protocol.h"

/* FILE là opaque stream do stdio quản lý. */
#include <stdio.h>

/** Trạng thái logger; không tự đồng bộ giữa nhiều thread. */
struct logger {
    /** FILE* do logger_open mở và logger_close đóng. */
    FILE *file;
    /** Tên component được mượn; chuỗi phải sống lâu hơn logger. */
    const char *component;
};

/**
 * @brief Mở file log ở chế độ append và gắn component.
 * @param logger Output: struct logger caller cấp phát.
 * @param path Input: đường dẫn file NUL-terminated.
 * @param component Input: tên component NUL-terminated, được mượn không copy.
 * @return 0 nếu mở thành công; -1 nếu tham số hoặc fopen lỗi.
 * @pre logger/path/component khác NULL.
 * @ownership Logger sở hữu FILE* sau thành công; logger_close giải phóng stream.
 * @thread_safety Không đồng bộ; caller serialize ghi nếu dùng chung logger.
 */
int logger_open(struct logger *logger, const char *path, const char *component);
/**
 * @brief Đóng stream nếu đang mở và đặt file thành NULL.
 * @param logger Input/Output: logger caller sở hữu; NULL được bỏ qua.
 * @return Không có.
 * @pre Nếu khác NULL, logger còn sống.
 * @ownership Đóng FILE* thuộc logger; không giải phóng struct logger/component.
 * @thread_safety Caller không gọi đồng thời với logger_message/logger_event.
 */
void logger_close(struct logger *logger);
/**
 * @brief Ghi metadata và payload của một frame, tự escape và che credential.
 * @param logger Input: logger đã mở.
 * @param direction Input: nhãn chiều truyền, ví dụ SEND/RECV; được mượn.
 * @param header Input: metadata frame còn hiệu lực trong lời gọi.
 * @param payload Input: payload có ít nhất header->payload_length byte.
 * @return Không có; lời gọi không hợp lệ được bỏ qua.
 * @pre logger/header/direction khác NULL; payload khác NULL nếu length > 0.
 * @ownership Không giữ payload hoặc các chuỗi đầu vào.
 * @thread_safety Không đồng bộ; caller serialize khi dùng chung logger.
 */
void logger_message(struct logger *logger, const char *direction,
                    const struct message_header *header,
                    const void *payload);
/**
 * @brief Ghi một event nội bộ theo một dòng log đã escape.
 * @param logger Input: logger đã mở.
 * @param level Input: nhãn mức log, được mượn trong lời gọi.
 * @param message Input: nội dung event NUL-terminated, được mượn.
 * @return Không có; lời gọi thiếu tham số được bỏ qua.
 * @pre logger/level/message khác NULL.
 * @ownership Không giữ hoặc giải phóng chuỗi đầu vào.
 * @thread_safety Không đồng bộ; caller serialize khi dùng chung logger.
 */
void logger_event(struct logger *logger, const char *level, const char *message);

#endif
