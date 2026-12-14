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
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static struct logger client_logger;
static char current_room_id[ROOM_ID_CAPACITY] = NO_ROOM;
static char pending_room_id[ROOM_ID_CAPACITY];

static struct {
    char room_id[ROOM_ID_CAPACITY];
    char auction_id[AUCTION_ID_CAPACITY];
    uint64_t deadline_ms;
    bool active;
} countdown;

static int is_safe_text(const char *text, size_t maximum_length, int allow_empty)
{
    const unsigned char *character = (const unsigned char *)text;
    size_t length = strlen(text);

    if ((!allow_empty && length == 0) || length >= maximum_length) {
        return 0;
    }
    while (*character != '\0') {
        if (*character < 0x20U || *character > 0x7eU ||
            *character == (unsigned char)'|') {
            return 0;
        }
        character++;
    }
    return 1;
}

static int send_request(int socket_fd, uint8_t type, uint32_t request_id,
                        const void *payload, size_t payload_length)
{
    struct message_header header;

    if (payload_length > PROTOCOL_MAX_PAYLOAD) {
        return PROTOCOL_ERROR;
    }
    header.magic = PROTOCOL_MAGIC;
    header.version = PROTOCOL_VERSION;
    header.type = type;
    header.request_id = request_id;
    header.payload_length = (uint32_t)payload_length;
    header.reserved = 0;
    if (send_message(socket_fd, &header, payload) != PROTOCOL_OK) {
        logger_event(&client_logger, "ERROR", "send_message failed");
        return PROTOCOL_ERROR;
    }
    logger_message(&client_logger, "SEND", &header, payload);
    return PROTOCOL_OK;
}

static void print_payload(const struct message *message)
{
    printf("%.*s\n", (int)message->header.payload_length,
           (const char *)message->payload);
}

static size_t split_payload(const struct message *message, char *text,
                            char **fields, size_t capacity)
{
    size_t count = 1;
    memcpy(text, message->payload, message->header.payload_length);
    text[message->header.payload_length] = '\0';
    fields[0] = text;
    for (char *pipe = strchr(text, '|'); pipe != NULL;
         pipe = strchr(fields[count - 1U], '|')) {
        if (count == capacity) {
            return 0;
        }
        *pipe = '\0';
        fields[count++] = pipe + 1;
    }
    return count;
}

static const char *group_number(const char *digits, char formatted[32])
{
    size_t length = strspn(digits, "0123456789");
    size_t written = 0;
    if (length == 0U || length > 20U || digits[length] != '\0') {
        return digits;
    }
    for (size_t index = 0; index < length; index++) {
        if (index > 0U && (length - index) % 3U == 0U) {
            formatted[written++] = '.';
        }
        formatted[written++] = digits[index];
    }
    formatted[written] = '\0';
    return formatted;
}

static int normalize_amount(char *text)
{
    bool grouped = strchr(text, '.') != NULL;
    bool first_group = true;
    size_t digits = 0;
    char *destination = text;

    for (const char *character = text; *character != '\0'; character++) {
        if (*character >= '0' && *character <= '9') {
            *destination++ = *character;
            digits++;
        } else if (*character == '.' && digits > 0U &&
                   (first_group ? digits <= 3U : digits == 3U)) {
            first_group = false;
            digits = 0;
        } else {
            return 0;
        }
    }
    *destination = '\0';
    return grouped ? digits == 3U : digits > 0U;
}

static uint64_t seconds_rounded_up(uint64_t milliseconds)
{
    return milliseconds / 1000U + (milliseconds % 1000U != 0U);
}

static int monotonic_ms(uint64_t *value)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0 || now.tv_sec < 0) {
        return -1;
    }
    *value = (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
    return 0;
}

static uint64_t update_countdown(const char *room_id, const char *auction_id,
                                 const char *milliseconds)
{
    uint64_t remaining = strtoull(milliseconds, NULL, 10);
    uint64_t now;

    if (milliseconds[0] != '\0' && milliseconds[strspn(milliseconds, "0123456789")] == '\0' &&
        remaining <= AUCTION_MAX_DURATION_MS &&
        is_safe_text(room_id, ROOM_ID_CAPACITY, 0) &&
        is_safe_text(auction_id, AUCTION_ID_CAPACITY, 0) &&
        monotonic_ms(&now) == 0 && now <= UINT64_MAX - remaining) {
        (void)snprintf(countdown.room_id, sizeof(countdown.room_id), "%s", room_id);
        (void)snprintf(countdown.auction_id, sizeof(countdown.auction_id), "%s", auction_id);
        countdown.deadline_ms = now + remaining;
        countdown.active = true;
    }
    return seconds_rounded_up(remaining);
}

static bool countdown_is_current(void)
{
    return countdown.active && strcmp(countdown.room_id, current_room_id) == 0;
}

static const char *status_text(const char *status)
{
    if (strcmp(status, "WAITING") == 0) return "Chờ chủ phòng bắt đầu";
    if (strcmp(status, "RUNNING") == 0) return "Đang đấu giá";
    if (strcmp(status, "ENDED") == 0) return "Đã kết thúc";
    return status;
}

static const char *error_text(const char *code)
{
    if (strcmp(code, "NOT_ROOM_OWNER") == 0) return "Chỉ chủ phòng mới được thực hiện.";
    if (strcmp(code, "NOT_ENOUGH_PARTICIPANTS") == 0) {
        return "Chưa đủ thành viên đã duyệt và đang kết nối. Chọn 2 để xem số người.";
    }
    if (strcmp(code, "ROOM_NOT_WAITING") == 0) return "Chỉ bắt đầu khi phòng đang chờ.";
    if (strcmp(code, "ROOM_CANNOT_REOPEN") == 0) return "Chỉ mở phiên mới sau khi kết thúc phiên hiện tại.";
    if (strcmp(code, "JOIN_REQUEST_NOT_FOUND") == 0) return "Không tìm thấy yêu cầu vào phòng.";
    if (strcmp(code, "INVALID_QUORUM") == 0) return "Số người tối thiểu phải từ 2 đến 32.";
    if (strcmp(code, "PARTICIPANT_OFFLINE") == 0) return "Người xin vào phòng đang mất kết nối.";
    if (strcmp(code, "AUCTION_NOT_ACTIVE") == 0) return "Phiên chưa bắt đầu hoặc đã hết giờ.";
    if (strcmp(code, "AUCTION_NOT_FOUND") == 0) return "Mã phiên không khớp. Xem lại trạng thái phòng.";
    if (strcmp(code, "ROOM_ENDED") == 0) return "Phiên đã kết thúc. Chờ chủ phòng mở phiên mới.";
    if (strcmp(code, "ROOM_RECONNECT_GRACE") == 0) return "Phòng đang giữ chỗ cho thành viên kết nối lại.";
    if (strcmp(code, "ROOM_FULL") == 0) return "Phòng đã đủ số thành viên tối đa.";
    if (strcmp(code, "ROOM_NOT_FOUND") == 0) return "Không tìm thấy phòng.";
    if (strcmp(code, "ALREADY_IN_ROOM") == 0) return "Hãy rời phòng hiện tại trước.";
    return code;
}

static int print_auction_message(const struct message *message)
{
    char text[PROTOCOL_MAX_PAYLOAD + 1U];
    char *fields[9];
    size_t count = split_payload(message, text, fields, 9U);
    char price[32], starting[32], step[32];

    if (count == 0U) return 0;
    switch (message->header.type) {
    case MSG_BID_UPDATE:
        if (count != 4U) return 0;
        printf("\n[%s / %s] Giá mới %s đ, đang dẫn đầu %s.\n",
               fields[0], fields[1], group_number(fields[2], price), fields[3]);
        break;
    case MSG_TIME_UPDATE:
    case MSG_AUCTION_STARTED:
        if (count != 3U) return 0;
        printf("\n[%s / %s] %s. Còn %" PRIu64 " giây.\n", fields[0], fields[1],
               message->header.type == MSG_AUCTION_STARTED
                   ? "ĐÃ BẮT ĐẦU, có thể đặt giá" : "Thời gian cập nhật",
               update_countdown(fields[0], fields[1], fields[2]));
        break;
    case MSG_TIME_WARNING:
        if (count != 3U) return 0;
        printf("\n[SẮP HẾT GIỜ] Phòng %s, phiên %s, còn %s giây.\n",
               fields[0], fields[1], fields[2]);
        break;
    case MSG_AUCTION_RESULT:
    case MSG_SAVED_AUCTION_RESULT: {
        const char *heading = message->header.type == MSG_SAVED_AUCTION_RESULT
                                  ? "KẾT QUẢ PHIÊN TRƯỚC" : "HẾT GIỜ";
        if (count == 5U && strcmp(fields[2], "SOLD") == 0) {
            printf("\n===== %s — PHÒNG %s / PHIÊN %s =====\n"
                   "Người thắng: %s\nGiá chốt: %s đ\n",
                   heading, fields[0], fields[1], fields[3], group_number(fields[4], price));
        } else if (count == 3U && strcmp(fields[2], "NO_BID") == 0) {
            printf("\n===== %s — PHÒNG %s / PHIÊN %s =====\n"
                   "Không có lượt đặt giá hợp lệ.\n", heading, fields[0], fields[1]);
        } else {
            return 0;
        }
        if (message->header.type == MSG_AUCTION_RESULT) {
            if (strcmp(countdown.room_id, fields[0]) == 0 &&
                strcmp(countdown.auction_id, fields[1]) == 0) {
                countdown.active = false;
            }
            puts("Chọn 7 để xem kết quả hoặc 4 để rời phòng.");
            puts("Chủ phòng có thể chọn 13 để mở phiên tiếp theo.");
        }
        break;
    }
    case MSG_AUCTION_STATE:
        if (count != 9U) return 0;
        printf("\nPhòng %s / Phiên %s — %s\n"
               "Giá khởi điểm: %s đ   Bước giá: %s đ\n",
               fields[0], fields[1], status_text(fields[2]),
               group_number(fields[6], starting), group_number(fields[7], step));
        if (strcmp(fields[4], NO_ROOM) != 0) {
            printf("%s: %s đ   %s: %s\n",
                   strcmp(fields[2], "ENDED") == 0 ? "Giá chốt" : "Giá hiện tại",
                   group_number(fields[3], price),
                   strcmp(fields[2], "ENDED") == 0 ? "Người thắng" : "Dẫn đầu", fields[4]);
        } else {
            puts("Chưa có giá hợp lệ.");
        }
        if (strcmp(fields[2], "RUNNING") == 0) {
            printf("Thời gian còn lại: %" PRIu64 " giây\n",
                   update_countdown(fields[0], fields[1], fields[5]));
        } else if (strcmp(countdown.room_id, fields[0]) == 0) {
            countdown.active = false;
        }
        printf("Lượt giá hợp lệ: %s\n", group_number(fields[8], price));
        break;
    case MSG_BID_RESULT:
        if (count == 3U && strcmp(fields[0], "OK") == 0) {
            printf("Đã nhận giá %s đ cho phòng %s. Đồng hồ được đặt lại.\n",
                   group_number(fields[2], price), fields[1]);
        } else if (count == 3U && strcmp(fields[1], "PRICE_TOO_LOW") == 0) {
            printf("Giá chưa đủ. Mức tối thiểu: %s đ.\n", group_number(fields[2], price));
        } else if (count == 2U && strcmp(fields[0], "FAIL") == 0) {
            printf("Từ chối đặt giá: %s\n", error_text(fields[1]));
        } else {
            return 0;
        }
        break;
    case MSG_JOIN_RESULT:
    case MSG_LEAVE_RESULT:
        if (count == 2U && strcmp(fields[0], "FAIL") == 0) {
            puts(error_text(fields[1]));
        } else if (count != 2U || (strcmp(fields[0], "OK") != 0 &&
                                  strcmp(fields[0], "PENDING") != 0)) {
            return 0;
        }
        break;
    case MSG_ROOM_STATE:
        if (count != 5U) return 0;
        printf("Phòng %s — %s — %s\nThành viên (%s): %s\n",
               fields[0], fields[1], status_text(fields[2]), fields[4],
               fields[3][0] ? fields[3] : "Chưa có");
        break;
    case MSG_LOBBY_STATE:
        if (count != 9U) return 0;
        if (strcmp(countdown.room_id, fields[0]) == 0 && strcmp(fields[2], "RUNNING") != 0) {
            countdown.active = false;
        }
        printf("\nPhòng %s / Phiên %s — %s\n"
               "Chủ phòng: %s | Đang online: %s/%s thành viên đã duyệt\n"
               "Tối thiểu để bắt đầu: %s online | Sức chứa: %s\n",
               fields[0], fields[1], status_text(fields[2]), fields[3],
               fields[4], fields[5], fields[6], fields[7]);
        if (strcmp(fields[8], "-") != 0) {
            printf("Yêu cầu chờ duyệt: %s. Chọn 10 để duyệt hoặc 11 để từ chối.\n", fields[8]);
        }
        break;
    case MSG_JOIN_DECISION:
        if (count != 2U || !is_safe_text(fields[0], ROOM_ID_CAPACITY, 0)) return 0;
        if (strcmp(fields[1], "APPROVED") == 0) {
            (void)snprintf(current_room_id, sizeof(current_room_id), "%s", fields[0]);
            pending_room_id[0] = '\0';
            printf("\nĐã được duyệt vào phòng %s. Chọn 7 để xem phiên.\n", fields[0]);
        } else if (strcmp(fields[1], "PENDING") == 0) {
            (void)snprintf(pending_room_id, sizeof(pending_room_id), "%s", fields[0]);
            printf("\nYêu cầu vào phòng %s đang chờ chủ phòng duyệt.\n", fields[0]);
        } else {
            if (strcmp(fields[0], pending_room_id) == 0) pending_room_id[0] = '\0';
            printf("\nYêu cầu vào phòng %s %s.\n", fields[0],
                   strcmp(fields[1], "CLOSED") == 0 ? "đã hết do phiên kết thúc" : "bị từ chối");
        }
        break;
    default: return 0;
    }
    return 1;
}

static int print_notification(const struct message *message)
{
    if (message->header.request_id != 0U || !print_auction_message(message)) return 0;
    fflush(stdout);
    return 1;
}

/* Returns 0 for the expected response, 1 for a server error, and -1 for I/O. */
static int receive_response_copy(int socket_fd, uint32_t request_id,
                                 uint8_t expected_type, const char *label,
                                 char *payload, size_t payload_capacity)
{
    struct message response;

    do {
        if (recv_message(socket_fd, &response) != PROTOCOL_OK) {
            logger_event(&client_logger, "ERROR", "receive frame failed");
            fprintf(stderr, "Khong the nhan phan hoi tu server.\n");
            return -1;
        }
        logger_message(&client_logger, "RECV", &response.header, response.payload);
    } while (print_notification(&response));
    if (response.header.request_id != request_id) {
        fprintf(stderr, "request_id phan hoi khong khop.\n");
        return -1;
    }
    if (response.header.type == MSG_ERROR) {
        char code[PROTOCOL_MAX_PAYLOAD + 1U];
        memcpy(code, response.payload, response.header.payload_length);
        code[response.header.payload_length] = '\0';
        printf("Yêu cầu bị từ chối: %s\n", error_text(code));
        return 1;
    }
    if (response.header.type != expected_type) {
        fprintf(stderr, "Loai phan hoi khong hop le: 0x%02x\n",
                response.header.type);
        return -1;
    }

    if (payload != NULL) {
        if (payload_capacity == 0U ||
            response.header.payload_length >= payload_capacity) {
            fprintf(stderr, "Payload phan hoi qua dai.\n");
            return -1;
        }
        memcpy(payload, response.payload, response.header.payload_length);
        payload[response.header.payload_length] = '\0';
    }

    if (!print_auction_message(&response)) {
        printf("%s: ", label);
        print_payload(&response);
    }
    if ((expected_type == MSG_JOIN_RESULT ||
         expected_type == MSG_LEAVE_RESULT ||
         expected_type == MSG_BID_RESULT) &&
        response.header.payload_length >= 4U &&
        strncmp((const char *)response.payload, "FAIL", 4U) == 0) {
        return 1;
    }
    return 0;
}

static int receive_response(int socket_fd, uint32_t request_id,
                            uint8_t expected_type, const char *label)
{
    return receive_response_copy(socket_fd, request_id, expected_type, label,
                                 NULL, 0U);
}

static int exchange_request(int socket_fd, uint8_t type, uint32_t request_id,
                            const void *payload, size_t payload_length,
                            uint8_t expected_type, const char *label)
{
    if (send_request(socket_fd, type, request_id, payload, payload_length) !=
        PROTOCOL_OK) {
        fprintf(stderr, "Khong the gui yeu cau den server.\n");
        return -1;
    }
    return receive_response(socket_fd, request_id, expected_type, label);
}

static int exchange_request_copy(int socket_fd, uint8_t type,
                                 uint32_t request_id,
                                 const void *payload, size_t payload_length,
                                 uint8_t expected_type, const char *label,
                                 char *response, size_t response_capacity)
{
    if (send_request(socket_fd, type, request_id, payload, payload_length) !=
        PROTOCOL_OK) {
        fprintf(stderr, "Khong the gui yeu cau den server.\n");
        return -1;
    }
    return receive_response_copy(socket_fd, request_id, expected_type, label,
                                 response, response_capacity);
}

static int request_auction_state(int socket_fd, uint32_t request_id,
                                 const char *room_id)
{
    return exchange_request(socket_fd, MSG_GET_AUCTION_STATE, request_id,
                            room_id, strlen(room_id), MSG_AUCTION_STATE,
                            "AUCTION_STATE");
}

static int synchronize_session(int socket_fd, uint32_t *request_id,
                               char current_room_id[ROOM_ID_CAPACITY])
{
    char response[ROOM_ID_CAPACITY + 3U];
    const char *room_id;
    int result;

    (*request_id)++;
    result = exchange_request_copy(socket_fd, MSG_GET_SESSION_STATE,
                                   *request_id, NULL, 0U,
                                   MSG_SESSION_STATE, "SESSION_STATE",
                                   response, sizeof(response));
    if (result != 0) {
        return result;
    }
    if (strncmp(response, "OK|", 3U) != 0) {
        fprintf(stderr, "SESSION_STATE khong hop le.\n");
        return -1;
    }
    room_id = response + 3U;
    if (!is_safe_text(room_id, ROOM_ID_CAPACITY, 0)) {
        fprintf(stderr, "Room ID trong SESSION_STATE khong hop le.\n");
        return -1;
    }
    (void)snprintf(current_room_id, ROOM_ID_CAPACITY, "%s", room_id);
    if (strcmp(current_room_id, NO_ROOM) == 0) {
        return 0;
    }

    (*request_id)++;
    return request_auction_state(socket_fd, *request_id, current_room_id);
}

static void trim_line_ending(char *text)
{
    text[strcspn(text, "\r\n")] = '\0';
}

static int countdown_poll_timeout(bool terminal, uint64_t *shown_seconds)
{
    uint64_t now;
    uint64_t remaining;
    uint64_t seconds;

    if (monotonic_ms(&now) != 0) {
        return -1;
    }
    remaining = now < countdown.deadline_ms ? countdown.deadline_ms - now : 0U;
    seconds = seconds_rounded_up(remaining);
    if (seconds != *shown_seconds) {
        if (terminal) {
            fputs("\r\033[2K", stdout);
        }
        printf("[%s / %s] Còn %" PRIu64 " giây%s", countdown.room_id, countdown.auction_id,
               seconds, seconds == 0U ? ". Đang chờ server chốt phiên." : "");
        if (!terminal) {
            putchar('\n');
        }
        fflush(stdout);
        *shown_seconds = seconds;
    }
    /* Wake up at the next displayed second, or wait for the server at zero. */
    return remaining > 0U ? (int)((remaining - 1U) % 1000U + 1U) : -1;
}

static int read_live_line_with_countdown(int socket_fd, char *text, size_t capacity,
                                         bool watch)
{
    struct pollfd descriptors[2];
    const char *terminal_type = watch ? getenv("TERM") : NULL;
    bool terminal = terminal_type != NULL && strcmp(terminal_type, "dumb") != 0 &&
                    isatty(STDOUT_FILENO);
    uint64_t shown_seconds = UINT64_MAX;

    descriptors[0].fd = STDIN_FILENO;
    descriptors[0].events = POLLIN;
    descriptors[1].fd = socket_fd;
    descriptors[1].events = POLLIN;

    for (;;) {
        int timeout = -1;
        int ready;
        size_t length;

        if (watch) {
            if (!countdown_is_current()) {
                return 1;
            }
            timeout = countdown_poll_timeout(terminal, &shown_seconds);
        }
        ready = poll(descriptors, 2, timeout);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (descriptors[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            struct message push;
            if (terminal && shown_seconds != UINT64_MAX) {
                fputs("\r\033[2K", stdout);
                fflush(stdout);
                shown_seconds = UINT64_MAX;
            }
            if (recv_message(socket_fd, &push) != PROTOCOL_OK) {
                return -1;
            }
            logger_message(&client_logger, "RECV",
                           &push.header, push.payload);
            if (!print_notification(&push)) {
                fprintf(stderr, "Nhan duoc message khong mong doi.\n");
                return -1;
            }
            descriptors[1].revents = 0;
        }
        if (descriptors[0].revents & (POLLIN | POLLHUP)) {
            if (fgets(text, (int)capacity, stdin) == NULL) {
                return 0;
            }
            length = strlen(text);
            if (length == capacity - 1U &&
                (length == 0U || text[length - 1U] != '\n')) {
                int character = getchar();
                if (character == '\n' || character == EOF) {
                    trim_line_ending(text);
                    return 1;
                }
                while ((character = getchar()) != '\n' &&
                       character != EOF) {
                }
                printf("Input qua dai.\n");
                text[0] = '\0';
                return 1;
            }
            trim_line_ending(text);
            return 1;
        }
    }
}

static int read_live_line(int socket_fd, char *text, size_t capacity)
{
    return read_live_line_with_countdown(socket_fd, text, capacity, false);
}

static void print_usage(const char *program)
{
    fprintf(stderr, "Su dung:\n");
    fprintf(stderr, "  %s [participant-name]\n", program);
    fprintf(stderr, "  %s --reconnect P001 SESSION_TOKEN\n", program);
}

int main(int argc, char *argv[])
{
    int socket_fd;
    int request_result;
    uint32_t request_id = 1;
    uint8_t initial_type = MSG_CONNECT;
    uint8_t expected_initial_type = MSG_CONNECT_RESULT;
    const char *initial_payload = "";
    size_t initial_payload_length = 0;
    char reconnect_payload[PARTICIPANT_ID_CAPACITY + SESSION_TOKEN_CAPACITY];
    struct sockaddr_in server_address;

    (void)snprintf(current_room_id, sizeof(current_room_id), "%s", NO_ROOM);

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

    request_result = exchange_request(socket_fd, initial_type, request_id,
                                      initial_payload, initial_payload_length,
                                      expected_initial_type,
                                      initial_type == MSG_CONNECT
                                          ? "CONNECT_RESULT"
                                          : "RECONNECT_RESULT");
    if (request_result != 0) {
        close(socket_fd);
        logger_close(&client_logger);
        return EXIT_FAILURE;
    }
    request_result = synchronize_session(socket_fd, &request_id,
                                         current_room_id);
    if (request_result != 0) {
        close(socket_fd);
        logger_close(&client_logger);
        return EXIT_FAILURE;
    }

    for (;;) {
        char command[ROOM_NAME_CAPACITY + 32U];

        printf("\n===== ONLINE AUCTION CLIENT =====\n");
        printf("1. Danh sách phòng\n"
               "2. Phòng chờ, chủ phòng và số người\n"
               "3. Xin vào phòng\n"
               "4. Rời phòng hoặc hủy yêu cầu\n"
               "5. Xem trạng thái theo mã phòng\n"
               "6. Đặt giá\n"
               "7. Xem phiên hiện tại và kết quả\n"
               "8. Hướng dẫn kết nối lại\n"
               "9. Thoát\n"
               "15. Theo dõi đếm ngược\n"
               "Chủ phòng: 10. Duyệt   11. Từ chối   12. Bắt đầu   13. Mở phiên mới\n"
               "14. Đặt số người tối thiểu để bắt đầu\n"
               "Chọn: ");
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
        if (strcmp(command, "9") == 0 || strcmp(command, "0") == 0 ||
            strcmp(command, "exit") == 0) {
            break;
        }

        request_id++;
        if (strcmp(command, "1") == 0) {
            request_result = exchange_request(socket_fd, MSG_LIST_ROOMS,
                                              request_id, NULL, 0,
                                              MSG_ROOM_LIST, "ROOM_LIST");
        } else if (strcmp(command, "2") == 0) {
            request_result = exchange_request(socket_fd, MSG_GET_LOBBY_STATE,
                                              request_id, NULL, 0U,
                                              MSG_LOBBY_STATE, "LOBBY_STATE");
        } else if (strcmp(command, "10") == 0 || strcmp(command, "11") == 0 ||
                   strcmp(command, "12") == 0 || strcmp(command, "13") == 0 ||
                   strcmp(command, "14") == 0) {
            char action[32];
            if (strcmp(command, "10") == 0 || strcmp(command, "11") == 0) {
                char participant_id[PARTICIPANT_ID_CAPACITY];
                printf("ID người xin vào phòng: ");
                fflush(stdout);
                if (read_live_line(socket_fd, participant_id, sizeof(participant_id)) <= 0 ||
                    !is_safe_text(participant_id, PARTICIPANT_ID_CAPACITY, 0)) {
                    continue;
                }
                (void)snprintf(action, sizeof(action), "%s|%s",
                               strcmp(command, "10") == 0 ? "APPROVE" : "REJECT",
                               participant_id);
            } else if (strcmp(command, "14") == 0) {
                char number[8];
                printf("Số người tối thiểu (2–32): ");
                fflush(stdout);
                if (read_live_line(socket_fd, number, sizeof(number)) <= 0) continue;
                (void)snprintf(action, sizeof(action), "QUORUM|%s", number);
            } else {
                (void)snprintf(action, sizeof(action), "%s",
                               strcmp(command, "12") == 0 ? "START" : "REOPEN");
            }
            request_result = exchange_request(socket_fd, MSG_ROOM_CONTROL,
                                              request_id, action, strlen(action),
                                              MSG_ROOM_CONTROL_RESULT, "Thao tác chủ phòng");
        } else if (strcmp(command, "3") == 0) {
            char room_id[ROOM_ID_CAPACITY];
            char joined[64];

            printf("[JOIN ROOM]\nRoom ID: ");
            fflush(stdout);
            if (read_live_line(socket_fd, room_id, sizeof(room_id)) <= 0) break;
            if (!is_safe_text(room_id, ROOM_ID_CAPACITY, 0)) {
                printf("Room ID khong hop le.\n");
                continue;
            }
            request_result = exchange_request_copy(socket_fd, MSG_JOIN_ROOM,
                                                   request_id, room_id, strlen(room_id),
                                                   MSG_JOIN_RESULT, "Yêu cầu vào phòng",
                                                   joined, sizeof(joined));
            if (request_result == 0 && strncmp(joined, "PENDING|", 8U) == 0) {
                (void)snprintf(pending_room_id, sizeof(pending_room_id), "%s", room_id);
                printf("Đang chờ chủ phòng %s duyệt.\n", room_id);
            } else if (request_result == 0) {
                (void)snprintf(current_room_id, sizeof(current_room_id),
                               "%s", room_id);
                pending_room_id[0] = '\0';
                printf("Đã vào phòng %s.\n", room_id);
                request_result = receive_response(socket_fd, request_id,
                                                  MSG_ROOM_STATE,
                                                  "ROOM_STATE");
                if (request_result == 0) {
                    request_id++;
                    request_result = request_auction_state(socket_fd,
                                                           request_id,
                                                           current_room_id);
                }
            }
        } else if (strcmp(command, "4") == 0) {
            char room_id[ROOM_ID_CAPACITY];

            if (strcmp(current_room_id, NO_ROOM) == 0 && pending_room_id[0] == '\0') {
                puts("Bạn chưa tham gia hoặc xin vào phòng nào.");
                continue;
            }
            (void)snprintf(room_id, sizeof(room_id), "%s", current_room_id);
            if (strcmp(room_id, NO_ROOM) == 0) {
                (void)snprintf(room_id, sizeof(room_id), "%s", pending_room_id);
            }
            request_result = exchange_request(socket_fd, MSG_LEAVE_ROOM,
                                              request_id, room_id,
                                              strlen(room_id),
                                              MSG_LEAVE_RESULT,
                                              "LEAVE_RESULT");
            if (request_result == 0) {
                (void)snprintf(current_room_id, sizeof(current_room_id),
                               "%s", NO_ROOM);
                countdown.active = false;
                pending_room_id[0] = '\0';
                printf("Bạn không còn tham gia hoặc chờ duyệt tại %s.\n", room_id);
                request_result = receive_response(socket_fd, request_id,
                                                  MSG_ROOM_STATE,
                                                  "ROOM_STATE");
            }
        } else if (strcmp(command, "5") == 0) {
            char room_id[ROOM_ID_CAPACITY];

            printf("Room ID: ");
            fflush(stdout);
            if (read_live_line(socket_fd, room_id, sizeof(room_id)) <= 0) {
                continue;
            }
            request_result = exchange_request(socket_fd, MSG_GET_ROOM_STATE,
                                              request_id, room_id,
                                              strlen(room_id),
                                              MSG_ROOM_STATE, "ROOM_STATE");
        } else if (strcmp(command, "15") == 0) {
            if (strcmp(current_room_id, NO_ROOM) == 0) {
                puts("Bạn chưa tham gia phòng.");
                continue;
            }
            request_result = request_auction_state(socket_fd, request_id, current_room_id);
            if (request_result == 0 && countdown_is_current()) {
                puts("Nhấn Enter để trở về menu.");
                request_result = read_live_line_with_countdown(socket_fd, command,
                                                                sizeof(command), true);
                if (request_result == 0) break;
            }
        } else if (strcmp(command, "7") == 0) {
            if (strcmp(current_room_id, NO_ROOM) == 0) {
                if (pending_room_id[0] != '\0') {
                    printf("Đang chờ chủ phòng %s duyệt.\n", pending_room_id);
                } else {
                    puts("Bạn chưa tham gia phòng.");
                }
            } else {
                printf("Current room: %s\n", current_room_id);
                request_result = request_auction_state(socket_fd, request_id,
                                                       current_room_id);
                if (request_result < 0) {
                    close(socket_fd);
                    logger_close(&client_logger);
                    return EXIT_FAILURE;
                }
            }
            continue;
        } else if (strcmp(command, "8") == 0) {
            printf("Reconnect tu terminal moi:\n");
            printf("  ./client --reconnect P001 <session-token>\n");
            continue;
        } else if (strcmp(command, "6") == 0) {
            char room_id[ROOM_ID_CAPACITY];
            char auction_id[AUCTION_ID_CAPACITY];
            char amount_text[64];
            char payload[ROOM_ID_CAPACITY + AUCTION_ID_CAPACITY + 80U];
            char *end;
            int64_t amount;

            if (strcmp(current_room_id, NO_ROOM) == 0) {
                puts("Cần vào một phòng đã bắt đầu đấu giá.");
                continue;
            }
            (void)snprintf(room_id, sizeof(room_id), "%s", current_room_id);
            printf("Đặt giá ở phòng %s. Nhập mã phiên: ", room_id);
            fflush(stdout);
            if (read_live_line(socket_fd, auction_id,
                                sizeof(auction_id)) <= 0) {
                continue;
            }
            printf("Nhập giá, ví dụ 1250000 hoặc 1.250.000: ");
            fflush(stdout);
            if (read_live_line(socket_fd, amount_text,
                                sizeof(amount_text)) <= 0) {
                continue;
            }

            if (!normalize_amount(amount_text) || !is_safe_text(auction_id, AUCTION_ID_CAPACITY, 0)) {
                puts("Mã phiên hoặc số tiền không hợp lệ.");
                continue;
            }
            errno = 0;
            amount = strtoll(amount_text, &end, 10);
            if (errno == ERANGE || end == amount_text || *end != '\0' ||
                amount_text[0] == '-' || amount_text[0] == '+' ||
                amount <= 0) {
                puts("Số tiền phải là số nguyên dương trong phạm vi hỗ trợ.");
                continue;
            }
            if (snprintf(payload, sizeof(payload), "%s|%s|%" PRId64,
                         room_id, auction_id, amount) >=
                (int)sizeof(payload)) {
                printf("Payload khong hop le.\n");
                continue;
            }
            request_result = exchange_request(socket_fd, MSG_PLACE_BID,
                                              request_id, payload,
                                              strlen(payload),
                                              MSG_BID_RESULT, "BID_RESULT");
        } else {
            printf("Lenh khong hop le.\n");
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
