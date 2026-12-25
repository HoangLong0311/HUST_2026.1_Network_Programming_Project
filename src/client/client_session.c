#include "client_internal.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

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

static int print_notification(const struct message *message)
{
    if (message->header.request_id != 0U) return 0;
    update_countdown_from_message(message);
    switch (message->header.type) {
    case MSG_BID_UPDATE:
    case MSG_TIME_UPDATE:
    case MSG_TIME_WARNING:
    case MSG_AUCTION_RESULT:
        break;
    default: return 0;
    }
    client_print_payload(message);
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
        printf("Loi tu server: ");
        client_print_payload(&response);
        return 1;
    }
    if (response.header.type != expected_type) {
        fprintf(stderr, "Loai phan hoi khong hop le: 0x%02x\n",
                response.header.type);
        return -1;
    }
    update_countdown_from_message(&response);

    if (payload != NULL) {
        if (payload_capacity == 0U ||
            response.header.payload_length >= payload_capacity) {
            fprintf(stderr, "Payload phan hoi qua dai.\n");
            return -1;
        }
        memcpy(payload, response.payload, response.header.payload_length);
        payload[response.header.payload_length] = '\0';
    }

    if (label != NULL && label[0] != '\0') {
        printf("%s: ", label);
    }
    client_print_payload(&response);
    if ((expected_type == MSG_JOIN_RESULT ||
         expected_type == MSG_LEAVE_RESULT ||
         expected_type == MSG_BID_RESULT) &&
        response.header.payload_length >= 4U &&
        strncmp((const char *)response.payload, "FAIL", 4U) == 0) {
        return 1;
    }
    return 0;
}

int receive_response(int socket_fd, uint32_t request_id,
                            uint8_t expected_type, const char *label)
{
    return receive_response_copy(socket_fd, request_id, expected_type, label,
                                 NULL, 0U);
}

int exchange_request(int socket_fd, uint8_t type, uint32_t request_id,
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

int exchange_request_copy(int socket_fd, uint8_t type,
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

int request_auction_state(int socket_fd, uint32_t request_id,
                                 const char *room_id)
{
    return exchange_request(socket_fd, MSG_GET_AUCTION_STATE, request_id,
                            room_id, strlen(room_id), MSG_AUCTION_STATE,
                            "TRANG THAI PHIEN");
}

int synchronize_session(int socket_fd, uint32_t *request_id,
                               char current_room_id[ROOM_ID_CAPACITY])
{
    char response[ROOM_ID_CAPACITY + 3U];
    const char *room_id;
    int result;

    (*request_id)++;
    result = exchange_request_copy(socket_fd, MSG_GET_SESSION_STATE,
                                   *request_id, NULL, 0U,
                                   MSG_SESSION_STATE, "TRANG THAI PHIEN",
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
    result = exchange_request(socket_fd, MSG_GET_ROOM_STATE, *request_id,
                              current_room_id, strlen(current_room_id),
                              MSG_ROOM_STATE, "THONG TIN VAT PHAM");
    if (result != 0) {
        return result;
    }
    (*request_id)++;
    return request_auction_state(socket_fd, *request_id, current_room_id);
}

static void trim_line_ending(char *text)
{
    text[strcspn(text, "\r\n")] = '\0';
}

int read_live_line(int socket_fd, char *text, size_t capacity)
{
    struct pollfd descriptors[2];
    descriptors[0].fd = STDIN_FILENO;
    descriptors[0].events = POLLIN;
    descriptors[1].fd = socket_fd;
    descriptors[1].events = POLLIN;

    for (;;) {
        int ready = poll(descriptors, 2, 1000);
        size_t length;

        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (ready == 0) {
            print_countdown_if_changed();
            continue;
        }
        if (descriptors[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            struct message push;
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
                int character;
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

