#include "client_internal.h"
#include "auction_state.h"
#include "logger.h"
#include "protocol.h"

#include <arpa/inet.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct logger client_logger;
char current_auction_id[AUCTION_ID_CAPACITY];
char current_participant_id[PARTICIPANT_ID_CAPACITY];
char current_item_name[ROOM_NAME_CAPACITY];
char current_room_id[ROOM_ID_CAPACITY];
uint64_t countdown_deadline_ms;
uint64_t countdown_last_displayed = UINT64_MAX;
int countdown_active;

/**
 * @function monotonic_ms: Đọc đồng hồ đơn điệu theo mili giây.
 * @param value: Nơi nhận thời điểm hiện tại.
 * @return: 0 nếu đọc thành công, -1 nếu clock lỗi hoặc giá trị tràn.
 */
static int monotonic_ms(uint64_t *value)
{
    struct timespec now;

    /* Dùng clock monotonic để countdown không nhảy khi giờ hệ thống đổi. */
    if (value == NULL || clock_gettime(CLOCK_MONOTONIC, &now) != 0 ||
        now.tv_sec < 0 ||
        (uint64_t)now.tv_sec > (UINT64_MAX - 999U) / 1000U) {
        return -1;
    }
    *value = (uint64_t)now.tv_sec * 1000U +
             (uint64_t)now.tv_nsec / 1000000U;
    return 0;
}

/**
 * @function set_countdown: Chuyển thời lượng còn lại thành deadline cục bộ.
 * @param remaining_ms: Số mili giây server báo còn lại.
 * @return: Không có; tắt đếm ngược nếu không tạo được deadline an toàn.
 */
static void set_countdown(uint64_t remaining_ms)
{
    uint64_t now;

    /* Không tạo deadline nếu phép cộng tràn; khi đó timer local phải tắt. */
    if (monotonic_ms(&now) != 0 ||
        now > UINT64_MAX - remaining_ms) {
        countdown_active = 0;
        return;
    }
    countdown_deadline_ms = now + remaining_ms;
    countdown_active = remaining_ms != 0U;
    countdown_last_displayed = UINT64_MAX;
}

/**
 * @function parse_u64_field: Tách và chuyển một trường số không dấu trong payload.
 * @param text: Payload có các trường ngăn cách bằng '|'; hàm có thể sửa chuỗi.
 * @param field_index: Chỉ số trường cần đọc, bắt đầu từ 0.
 * @param value: Nơi nhận số đã chuyển đổi.
 * @return: 0 nếu trường là số hợp lệ, -1 nếu thiếu trường hoặc sai định dạng.
 */
static int parse_u64_field(char *text, size_t field_index, uint64_t *value)
{
    char *field = text;
    size_t index;
    char *end;
    unsigned long long parsed;

    /* Bỏ qua đúng số dấu phân cách để lấy trường được chỉ định. */
    for (index = 0; index < field_index; index++) {
        field = strchr(field, '|');
        if (field == NULL) {
            return -1;
        }
        field++;
    }
    end = strchr(field, '|');
    /* Cắt trường tại delimiter để strtoull không tiêu thụ phần tiếp theo. */
    if (end != NULL) {
        *end = '\0';
    }
    if (*field == '\0') {
        return -1;
    }
    /* Chỉ chấp nhận chữ số trước chuyển đổi để loại dấu và khoảng trắng. */
    for (end = field; *end != '\0'; end++) {
        if (*end < '0' || *end > '9') {
            return -1;
        }
    }
    errno = 0;
    parsed = strtoull(field, &end, 10);
    if (errno == ERANGE || *end != '\0') {
        return -1;
    }
    *value = (uint64_t)parsed;
    return 0;
}

/**
 * @function update_countdown_from_message: Đồng bộ timer local theo thông điệp server.
 * @param message: Thông điệp trạng thái, cập nhật timer hoặc kết quả kết thúc.
 * @return: Không có; kết quả kết thúc tắt timer, trạng thái hợp lệ đặt deadline mới.
 */
void update_countdown_from_message(const struct message *message)
{
    char payload[PROTOCOL_MAX_PAYLOAD + 1U];
    uint64_t remaining;
    size_t field_index;

    /* Kết quả cuối dừng countdown ngay cả khi còn snapshot thời gian cũ. */
    if (message->header.type == MSG_AUCTION_RESULT) {
        /* Kết quả kết thúc thay thế mọi snapshot timer nhận trước đó. */
        countdown_active = 0;
        countdown_last_displayed = UINT64_MAX;
        return;
    }
    /* Mỗi loại message đặt remaining_ms ở vị trí khác nhau trong payload. */
    if (message->header.type == MSG_AUCTION_STATE) {
        const char *auction_id;
        const char *field_end;
        size_t auction_id_length;

        current_auction_id[0] = '\0';
        auction_id = memchr(message->payload, '|',
                            message->header.payload_length);
        if (auction_id == NULL) {
            return;
        }
        auction_id++;
        field_end = memchr(auction_id, '|',
                           message->header.payload_length -
                               (size_t)(auction_id - (const char *)message->payload));
        if (field_end == NULL) {
            return;
        }
        auction_id_length = (size_t)(field_end - auction_id);
        if (auction_id_length == 0U ||
            auction_id_length >= sizeof(current_auction_id)) {
            return;
        }
        memcpy(current_auction_id, auction_id, auction_id_length);
        current_auction_id[auction_id_length] = '\0';
        /* AUCTION_STATE đặt số mili giây còn lại tại trường thứ 5. */
        field_index = 5U;
    } else if (message->header.type == MSG_TIME_UPDATE) {
        field_index = 2U;
    } else {
        return;
    }
    /* Thêm NUL vào bản sao để parser chuỗi không đọc ra ngoài payload frame. */
    memcpy(payload, message->payload, message->header.payload_length);
    payload[message->header.payload_length] = '\0';
    if (parse_u64_field(payload, field_index, &remaining) == 0) {
        set_countdown(remaining);
    }
}

/**
 * @function print_countdown_if_changed: Tính giây còn lại và chỉ xử lý khi giá trị đổi.
 * @return: Không có.
 */
void print_countdown_if_changed(void)
{
    uint64_t now;
    uint64_t remaining_ms;
    uint64_t remaining_seconds;

    if (!countdown_active || monotonic_ms(&now) != 0) {
        return;
    }
    /* Khi qua deadline clamp về 0; làm tròn lên để UI không hiện 0 quá sớm. */
    remaining_ms = now >= countdown_deadline_ms
                       ? 0U
                       : countdown_deadline_ms - now;
    remaining_seconds = remaining_ms / 1000U +
                        (remaining_ms % 1000U != 0U ? 1U : 0U);
    if (remaining_seconds == countdown_last_displayed) {
        return;
    }
    countdown_last_displayed = remaining_seconds;
    fflush(stdout);
}

/**
 * @function is_safe_text: Kiểm tra chuỗi đầu vào có an toàn cho payload hay không.
 * @param text: Chuỗi cần xác thực.
 * @param maximum_length: Dung lượng trường đích bao gồm NUL.
 * @param allow_empty: Cho phép chuỗi rỗng nếu khác 0.
 * @return: 1 nếu chuỗi nằm trong giới hạn và không chứa ký tự điều khiển/dấu '|'.
 */
int is_safe_text(const char *text, size_t maximum_length, int allow_empty)
{
    const unsigned char *character = (const unsigned char *)text;
    size_t length = strlen(text);

    if ((!allow_empty && length == 0) || length >= maximum_length) {
        return 0;
    }
    /* Chuỗi an toàn không chứa ký tự điều khiển hoặc delimiter của protocol. */
    while (*character != '\0') {
        if (*character < 0x20U || *character > 0x7eU ||
            *character == (unsigned char)'|') {
            return 0;
        }
        character++;
    }
    return 1;
}

/**
 * @function print_usage: Hiển thị cú pháp chạy client.
 * @param program: Tên chương trình dùng trong hướng dẫn.
 * @return: Không có.
 */
static void print_usage(const char *program)
{
    fprintf(stderr, "Su dung:\n");
    fprintf(stderr, "  %s [participant-name]\n", program);
    fprintf(stderr, "  %s --reconnect P001 SESSION_TOKEN\n", program);
}

/**
 * @function main: Kết nối server, xác thực phiên và điều phối lệnh người dùng.
 * @param argc: Số lượng đối số dòng lệnh.
 * @param argv: Tên tham gia hoặc cặp mã phiên/token reconnect.
 * @return: EXIT_SUCCESS khi thoát bình thường, EXIT_FAILURE nếu kết nối/giao thức lỗi.
 */
int main(int argc, char *argv[])
{
    int socket_fd;
    int request_result;
    uint32_t request_id = 1;
    uint8_t initial_type = MSG_CONNECT;
    uint8_t expected_initial_type = MSG_CONNECT_RESULT;
    const char *initial_payload = "";
    size_t initial_payload_length = 0;
    char initial_response[PROTOCOL_MAX_PAYLOAD + 1U];
    char reconnect_payload[PARTICIPANT_ID_CAPACITY + SESSION_TOKEN_CAPACITY];
    struct sockaddr_in server_address;

    (void)snprintf(current_room_id, sizeof(current_room_id), "%s", NO_ROOM);

    /* Chọn một trong hai handshake: tạo participant mới hoặc khôi phục session. */
    if (argc == 2) {
        if (strcmp(argv[1], "--reconnect") == 0 ||
            !is_safe_text(argv[1], PARTICIPANT_NAME_CAPACITY, 0)) {
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
        initial_payload = argv[1];
        initial_payload_length = strlen(initial_payload);
    } else if (argc == 4 && strcmp(argv[1], "--reconnect") == 0) {
        int written;

        if (!is_safe_text(argv[2], PARTICIPANT_ID_CAPACITY, 0) ||
            !is_safe_text(argv[3], SESSION_TOKEN_CAPACITY, 0)) {
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
        written = snprintf(reconnect_payload, sizeof(reconnect_payload),
                           "%s|%s", argv[2], argv[3]);
        if (written < 0 || (size_t)written >= sizeof(reconnect_payload)) {
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
        initial_type = MSG_RECONNECT;
        expected_initial_type = MSG_RECONNECT_RESULT;
        initial_payload = reconnect_payload;
        initial_payload_length = (size_t)written;
    } else if (argc != 1) {
        print_usage(argv[0]);
        return EXIT_FAILURE;
    }

    /* Lỗi gửi trên socket được xử lý qua return code thay vì signal kết thúc client. */
    signal(SIGPIPE, SIG_IGN);
    (void)setvbuf(stdin, NULL, _IONBF, 0);
    if (logger_open(&client_logger, "auction.log", "CLIENT") != 0) {
        perror("auction.log");
        return EXIT_FAILURE;
    }
    socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_fd < 0) {
        perror("socket");
        logger_close(&client_logger);
        return EXIT_FAILURE;
    }

    memset(&server_address, 0, sizeof(server_address));
    server_address.sin_family = AF_INET;
    server_address.sin_port = htons(SERVER_PORT);
    if (inet_pton(AF_INET, "127.0.0.1", &server_address.sin_addr) <= 0 ||
        connect(socket_fd, (struct sockaddr *)&server_address,
                sizeof(server_address)) < 0) {
        perror("connect");
        close(socket_fd);
        logger_close(&client_logger);
        return EXIT_FAILURE;
    }

    /* Hoàn tất xác thực ban đầu trước khi dùng request ID cho các thao tác menu. */
    request_result = exchange_request_copy(
        socket_fd, initial_type, request_id, initial_payload,
        initial_payload_length, expected_initial_type,
        initial_type == MSG_CONNECT ? "KET NOI" : "KET NOI LAI",
        initial_response, sizeof(initial_response));
    if (request_result != 0) {
        close(socket_fd);
        logger_close(&client_logger);
        return EXIT_FAILURE;
    }
    /* Lưu participant ID để hiển thị và dựng lệnh reconnect cho phiên này. */
    if (strncmp(initial_response, "OK|", 3U) == 0) {
        char *separator = strchr(initial_response + 3U, '|');
        if (separator != NULL &&
            (size_t)(separator - (initial_response + 3U)) <
                sizeof(current_participant_id)) {
            size_t id_length = (size_t)(separator - (initial_response + 3U));
            memcpy(current_participant_id, initial_response + 3U, id_length);
            current_participant_id[id_length] = '\0';
        }
    }
    request_result = synchronize_session(socket_fd, &request_id,
                                         current_room_id);
    if (request_result != 0) {
        close(socket_fd);
        logger_close(&client_logger);
        return EXIT_FAILURE;
    }

    /* Mỗi vòng chỉ đọc một lệnh; notification vẫn được xử lý bên trong read_live_line. */
    for (;;) {
        char command[ROOM_NAME_CAPACITY + 32U];

        printf("\n** PHIEN DAU GIA TRUC TUYEN **\n");
        printf("Participant: %s\n", current_participant_id[0] == '\0'
                                                   ? "da ket noi"
                                                   : current_participant_id);
        printf("Vat pham hien tai: %s\n",
               current_item_name[0] == '\0' ? "chua tham gia dau gia"
                                            : current_item_name);
        printf("  1. Danh sach vat pham          5. Dat gia\n");
        printf("  2. Tham gia dau gia            6. Xem phien hien tai\n");
        printf("  3. Roi phien dau gia           7. Ket noi lai\n");
        printf("  4. Thong tin vat pham          8. Thoat\n");
        printf("Lua chon: ");
        fflush(stdout);
        request_result = read_live_line(socket_fd, command, sizeof(command));
        if (request_result == 0) {
            break;
        }
        if (request_result < 0) {
            close(socket_fd);
            logger_close(&client_logger);
            return EXIT_FAILURE;
        }
        if (request_result > 1) {
            continue;
        }
        if (strcmp(command, "8") == 0 || strcmp(command, "0") == 0 ||
            strcmp(command, "exit") == 0) {
            break;
        }

        /* ID tăng theo từng request để response không bị ghép nhầm. */
        request_id++;
        if (strcmp(command, "1") == 0) {
            request_result = exchange_request(socket_fd, MSG_LIST_ROOMS,
                                              request_id, NULL, 0,
                                              MSG_ROOM_LIST, "");
        } else if (strcmp(command, "2") == 0) {
            char room_id[ROOM_ID_CAPACITY];

            printf("\nNhap ma vat pham muon dau gia: ");
            fflush(stdout);
            if (read_live_line(socket_fd, room_id, sizeof(room_id)) <= 0) break;
            if (!is_safe_text(room_id, ROOM_ID_CAPACITY, 0)) {
            printf("Ma vat pham khong hop le.\n");
                continue;
            }
            printf("Dang vao phien dau gia vat pham %s...\n", room_id);
            request_result = exchange_request(socket_fd, MSG_JOIN_ROOM,
                                              request_id, room_id,
                                              strlen(room_id),
                                              MSG_JOIN_RESULT, "KET QUA THAM GIA");
            /* Server xác nhận join trước; sau đó lấy room state và auction snapshot. */
            if (request_result == 0) {
                (void)snprintf(current_room_id, sizeof(current_room_id),
                               "%s", room_id);
                current_auction_id[0] = '\0';
                printf("Da vao phien dau gia vat pham %s.\n", room_id);
                request_result = receive_response(socket_fd, request_id,
                                                  MSG_ROOM_STATE,
                                                  "");
                if (request_result == 0) {
                    request_id++;
                    request_result = request_auction_state(socket_fd,
                                                           request_id,
                                                           current_room_id);
                }
            } else if (request_result == 1) {
                printf("Khong the vao phien dau gia.\n");
            }
        } else if (strcmp(command, "3") == 0) {
            char room_id[ROOM_ID_CAPACITY];

            /* Không gửi lệnh leave nếu client chưa có membership hiện tại. */
            if (strcmp(current_room_id, NO_ROOM) == 0) {
                printf("Ban chua tham gia phien dau gia nao.\n");
                continue;
            }
            printf("Dang roi phien dau gia vat pham %s...\n",
                   current_item_name[0] == '\0' ? current_room_id : current_item_name);
            (void)snprintf(room_id, sizeof(room_id), "%s", current_room_id);
            request_result = exchange_request(socket_fd, MSG_LEAVE_ROOM,
                                              request_id, room_id,
                                              strlen(room_id),
                                              MSG_LEAVE_RESULT,
                                              "KET QUA ROI PHIEN");
            if (request_result == 0) {
                (void)snprintf(current_room_id, sizeof(current_room_id),
                               "%s", NO_ROOM);
                current_item_name[0] = '\0';
                current_auction_id[0] = '\0';
                countdown_active = 0;
                countdown_last_displayed = UINT64_MAX;
                printf("Da roi phien dau gia.\n");
                request_result = receive_response(socket_fd, request_id,
                                                  MSG_ROOM_STATE,
                                                  "");
            }
        } else if (strcmp(command, "4") == 0) {
            char room_id[ROOM_ID_CAPACITY];

            printf("Nhap ma vat pham: ");
            fflush(stdout);
            if (read_live_line(socket_fd, room_id, sizeof(room_id)) <= 0) {
                continue;
            }
            request_result = exchange_request(socket_fd, MSG_GET_ROOM_STATE,
                                              request_id, room_id,
                                              strlen(room_id),
                                              MSG_ROOM_STATE, "");
        } else if (strcmp(command, "6") == 0) {
            if (strcmp(current_room_id, NO_ROOM) == 0) {
            printf("Ban chua tham gia phien dau gia nao.\n");
            } else {
                printf("Trang thai phien cua vat pham %s:\n",
                       current_item_name[0] == '\0' ? current_room_id : current_item_name);
                request_result = request_auction_state(socket_fd, request_id,
                                                       current_room_id);
                if (request_result < 0) {
                    close(socket_fd);
                    logger_close(&client_logger);
                    return EXIT_FAILURE;
                }
            }
            continue;
        } else if (strcmp(command, "7") == 0) {
            printf("De ket noi lai tu terminal moi, chay:\n");
            printf("  ./client --reconnect %s <session-token>\n",
                   current_participant_id[0] == '\0'
                       ? "Pxxx" : current_participant_id);
            continue;
        } else if (strcmp(command, "5") == 0) {
            char amount_text[64];
            char payload[ROOM_ID_CAPACITY + AUCTION_ID_CAPACITY + 80U];
            char *end;
            int64_t amount;

            if (strcmp(current_room_id, NO_ROOM) == 0) {
                printf("Hay tham gia phien dau gia truoc khi dat gia.\n");
                continue;
            }
            if (current_auction_id[0] == '\0') {
                printf("Chua co du lieu phien. Hay tai lai thong tin vat pham.\n");
                continue;
            }
            printf("\nVat pham %s | Phien %s\nNhap muc gia (VND): ",
                   current_item_name[0] == '\0' ? current_room_id : current_item_name,
                   current_auction_id);
            fflush(stdout);
            if (read_live_line(socket_fd, amount_text,
                                sizeof(amount_text)) <= 0) {
                continue;
            }

            /* Từ chối số có ký tự thừa hoặc dấu để payload bid có biểu diễn duy nhất. */
            errno = 0;
            amount = strtoll(amount_text, &end, 10);
            if (errno == ERANGE || end == amount_text || *end != '\0' ||
                amount_text[0] == '-' || amount_text[0] == '+' ||
                amount <= 0) {
                printf("Gia khong hop le. Hay nhap so nguyen duong.\n");
                continue;
            }
            if (snprintf(payload, sizeof(payload), "%s|%s|%" PRId64,
                         current_room_id, current_auction_id, amount) >=
                (int)sizeof(payload)) {
                printf("Payload khong hop le.\n");
                continue;
            }
            /* Chỉ server là nguồn quyết định cuối cùng về mức giá và thứ tự bid. */
            request_result = exchange_request(socket_fd, MSG_PLACE_BID,
                                              request_id, payload,
                                              strlen(payload),
                                              MSG_BID_RESULT, "KET QUA DAT GIA");
            if (request_result == 0) {
                printf("Dat gia thanh cong.\n");
            } else if (request_result == 1) {
                printf("Dat gia khong thanh cong. Kiem tra gia toi thieu hoac trang thai phien.\n");
            }
        } else {
            printf("Lua chon khong hop le. Vui long chon tu 1 den 8.\n");
            continue;
        }

        if (request_result < 0) {
            close(socket_fd);
            logger_close(&client_logger);
            return EXIT_FAILURE;
        }
    }

    close(socket_fd);
    logger_close(&client_logger);
    return EXIT_SUCCESS;
}
