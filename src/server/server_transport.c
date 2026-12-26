#include "server_internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/**
 * @function process_message: Phân quyền và điều phối một frame đến handler phù hợp.
 * @param client: Kết nối gửi frame.
 * @param message: Frame đã được ghép và giải mã.
 * @param state: Trạng thái đấu giá dùng để xử lý yêu cầu.
 * @param clients: Danh sách kết nối cho các thông báo đẩy.
 * @param client_count: Số kết nối trong danh sách.
 * @return: PROTOCOL_OK nếu handler xếp phản hồi thành công, mã lỗi nếu thất bại.
 */
static int process_message(struct client_connection *client,
                           const struct message *message,
                           struct auction_state *state,
                           struct client_connection *clients,
                           size_t client_count)
{
    int response_result;
    uint64_t now;

    /* Cập nhật timer trước request để bid đến sau deadline không được nhận. */
    if (monotonic_ms(&now) != 0) {
        return PROTOCOL_ERROR;
    }
    process_timers(state, now, clients, client_count);

    logger_message(&server_logger, "RECV", &message->header, message->payload);
    /* Loại message quyết định handler; mỗi nhánh tự kiểm tra quyền và payload. */
    switch (message->header.type) {
    case MSG_CONNECT:
        response_result = handle_connect(client->socket_fd, message, state,
                                         &client->participant);
        break;
    case MSG_RECONNECT:
        response_result = handle_reconnect(client->socket_fd, message, state,
                                           &client->participant,
                                           clients, client_count);
        if (response_result == PROTOCOL_OK && client->participant != NULL) {
            send_timer_snapshot(client, state, now);
        }
        break;
    case MSG_LIST_ROOMS:
        if (client->participant == NULL) {
            response_result = send_error(client->socket_fd,
                                         message->header.request_id,
                                         "NOT_CONNECTED");
        } else if (message->header.payload_length != 0U) {
            response_result = send_error(client->socket_fd,
                                         message->header.request_id,
                                         "UNEXPECTED_PAYLOAD");
        } else {
            response_result = send_room_list(client->socket_fd,
                                             message->header.request_id, state);
        }
        break;
    case MSG_CREATE_ROOM:
        response_result = send_error(client->socket_fd,
                                     message->header.request_id,
                                     "CREATE_ROOM_NOT_ALLOWED");
        break;
    case MSG_JOIN_ROOM:
        response_result = handle_join_room(client->socket_fd, message, state,
                                           client->participant);
        if (response_result == PROTOCOL_OK && client->participant != NULL &&
            message->header.payload_length == strlen(client->participant->current_room_id) &&
            memcmp(message->payload, client->participant->current_room_id,
                   message->header.payload_length) == 0) {
            send_timer_snapshot(client, state, now);
        }
        break;
    case MSG_LEAVE_ROOM:
        response_result = handle_leave_room(client->socket_fd, message, state,
                                            client->participant);
        break;
    case MSG_GET_ROOM_STATE: {
        char room_id[ROOM_ID_CAPACITY];
        const struct auction_room *room;

        if (client->participant == NULL) {
            response_result = send_error(client->socket_fd,
                                         message->header.request_id,
                                         "INVALID_PARTICIPANT");
        } else if (payload_to_text(message, room_id, sizeof(room_id),
                                   0, 0) != 0) {
            response_result = send_error(client->socket_fd,
                                         message->header.request_id,
                                         "INVALID_ROOM_ID");
        } else {
            room = auction_room_find_const(state, room_id);
            if (room == NULL) {
                response_result = send_error(client->socket_fd,
                                             message->header.request_id,
                                             "ROOM_NOT_FOUND");
            } else {
                response_result = send_room_state(client->socket_fd,
                                                  message->header.request_id,
                                                  room);
            }
        }
        break;
    }
    case MSG_GET_SESSION_STATE:
        if (client->participant == NULL) {
            response_result = send_error(client->socket_fd,
                                         message->header.request_id,
                                         "NOT_CONNECTED");
        } else if (message->header.payload_length != 0U) {
            response_result = send_error(client->socket_fd,
                                         message->header.request_id,
                                         "UNEXPECTED_PAYLOAD");
        } else {
            response_result = send_session_state(client->socket_fd,
                                                 message->header.request_id,
                                                 client->participant);
        }
        break;
    case MSG_GET_AUCTION_STATE: {
        char room_id[ROOM_ID_CAPACITY];
        const struct auction_room *room;

        if (client->participant == NULL) {
            response_result = send_error(client->socket_fd,
                                         message->header.request_id,
                                         "NOT_CONNECTED");
        } else if (payload_to_text(message, room_id, sizeof(room_id),
                                   0, 0) != 0) {
            response_result = send_error(client->socket_fd,
                                         message->header.request_id,
                                         "INVALID_ROOM_ID");
        } else if ((room = auction_room_find_const(state, room_id)) == NULL) {
            response_result = send_error(client->socket_fd,
                                         message->header.request_id,
                                         "ROOM_NOT_FOUND");
        } else if (strcmp(client->participant->current_room_id,
                          room_id) != 0) {
            response_result = send_error(client->socket_fd,
                                         message->header.request_id,
                                         strcmp(client->participant->current_room_id,
                                                NO_ROOM) == 0
                                             ? "NOT_IN_ROOM"
                                             : "ROOM_MISMATCH");
        } else if (!participant_in_room(room, client->participant->id)) {
            response_result = send_error(client->socket_fd,
                                         message->header.request_id,
                                         "NOT_IN_ROOM");
        } else {
            response_result = send_auction_state(client->socket_fd,
                                                 message->header.request_id,
                                                 room, now);
        }
        break;
    }
    case MSG_PLACE_BID:
        response_result = handle_place_bid(client->socket_fd, message, state,
                                           client->participant,
                                           clients, client_count);
        break;
    default:
        response_result = send_error(client->socket_fd,
                                     message->header.request_id,
                                     "UNKNOWN_MESSAGE_TYPE");
        break;
    }

    return response_result;
}

/**
 * @function process_input: Tách các frame hoàn chỉnh khỏi bộ đệm đầu vào.
 * @param client: Kết nối đang giữ dữ liệu nhận dở.
 * @param state: Trạng thái dùng khi dispatch từng frame.
 * @param clients: Danh sách kết nối đang hoạt động.
 * @param client_count: Số kết nối trong danh sách.
 * @return: 0 nếu còn chờ thêm byte hoặc xử lý xong, -1 nếu header/handler lỗi.
 */
static int process_input(struct client_connection *client,
                         struct auction_state *state,
                         struct client_connection *clients,
                         size_t client_count)
{
    while (client->input_length >= PROTOCOL_HEADER_SIZE) {
        struct message message = {0};
        struct message_header header;
        size_t frame_length;

        /* Header không hợp lệ làm mất ranh giới frame nên đóng riêng client này. */
        if (decode_header(client->input, &header) != PROTOCOL_OK) {
            logger_event(&server_logger, "ERROR",
                         "invalid frame header; closing client");
            return -1;
        }
        frame_length = PROTOCOL_HEADER_SIZE + header.payload_length;
        /* Frame chưa đủ byte thì giữ nguyên buffer chờ lần recv kế tiếp. */
        if (client->input_length < frame_length) {
            return 0;
        }
        /* Xử lý frame hiện tại rồi giữ nguyên mọi byte thuộc frame kế tiếp. */
        message.header = header;
        if (header.payload_length > 0) {
            memcpy(message.payload, client->input + PROTOCOL_HEADER_SIZE,
                   header.payload_length);
        }
        client->input_length -= frame_length;
        /* Dồn dữ liệu còn lại vì một lần recv có thể chứa nhiều frame. */
        if (client->input_length > 0) {
            memmove(client->input, client->input + frame_length,
                    client->input_length);
        }
        if (process_message(client, &message, state,
                            clients, client_count) != PROTOCOL_OK) {
            return -1;
        }
    }
    return 0;
}

/**
 * @function read_client: Đọc không chặn và tích lũy dữ liệu từ một socket client.
 * @param client: Kết nối cần đọc.
 * @param state: Trạng thái đấu giá dùng để xử lý frame.
 * @param clients: Danh sách kết nối cho handler và broadcast.
 * @param client_count: Số kết nối trong danh sách.
 * @return: 0 nếu tiếp tục, 1 nếu peer đóng sạch, -1 nếu frame/socket lỗi.
 */
int read_client(struct client_connection *client,
                        struct auction_state *state,
                        struct client_connection *clients,
                        size_t client_count)
{
    unsigned int reads = 0;
    /* Giới hạn lượt đọc để client gửi liên tục không chiếm cả vòng poll. */
    while (reads++ < 16U) {
        ssize_t received;

        if (client->input_length == sizeof(client->input)) {
            logger_event(&server_logger, "ERROR",
                         "client input buffer exhausted");
            return -1;
        }
        received = recv(client->socket_fd,
                        client->input + client->input_length,
                        sizeof(client->input) - client->input_length,
                        MSG_DONTWAIT);
        /* Mốc timeout bắt đầu khi buffer chuyển từ rỗng sang chứa frame dở. */
        if (received > 0) {
            int was_empty = client->input_length == 0U;

            client->input_length += (size_t)received;
            if (was_empty && monotonic_ms(&client->input_started_ms) != 0) {
                return -1;
            }
            if (process_input(client, state, clients, client_count) != 0) {
                return -1;
            }
            if (client->input_length == 0U) {
                client->input_started_ms = 0U;
            }
            continue;
        }
        /* EOF giữa frame là protocol lỗi; EOF ở ranh giới frame là đóng sạch. */
        if (received == 0) {
            if (client->input_length != 0) {
                logger_event(&server_logger, "ERROR",
                             "client disconnected during frame");
                return -1;
            }
            return 1;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        logger_event(&server_logger, "ERROR", "client recv failed");
        return -1;
    }
    return 0;
}

/**
 * @function write_client: Gửi dần hàng đợi đầu ra qua socket không chặn.
 * @param client: Kết nối chứa hàng đợi cần gửi.
 * @return: 0 nếu gửi xong hoặc socket đang tạm bận, -1 nếu lỗi không thể phục hồi.
 */
int write_client(struct client_connection *client)
{
    /* Tiếp tục gửi từ offset đã tiến triển vì send không chặn có thể gửi một phần. */
    while (client->output_offset < client->output_length) {
        ssize_t sent = send(client->socket_fd,
                            client->output + client->output_offset,
                            client->output_length - client->output_offset,
                            MSG_DONTWAIT);
        if (sent > 0) {
            client->output_offset += (size_t)sent;
            if (client->output_offset < client->output_length &&
                monotonic_ms(&client->output_progress_ms) != 0) {
                return -1;
            }
        } else if (sent < 0 && errno == EINTR) {
            continue;
        } else if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            /* Socket tạm đầy; giữ queue để poll báo POLLOUT rồi thử lại. */
            return 0;
        } else {
            return -1;
        }
    }
    client->output_offset = 0;
    client->output_progress_ms = 0;
    client->output_length = 0;
    return 0;
}

/**
 * @function close_client: Đóng socket và giải phóng trạng thái gắn với kết nối.
 * @param client: Kết nối cần dọn dẹp.
 * @return: Không có.
 */
void close_client(struct client_connection *client)
{
    if (client->participant != NULL) {
        char event[160];
        (void)snprintf(event, sizeof(event),
                       "[DISCONNECT] %s disconnected, membership preserved %s",
                       client->participant->id,
                       client->participant->current_room_id);
        logger_event(&server_logger, "INFO", event);
    }
    /* Membership được giữ trong participant; đóng transport không xóa phiên. */
    if (client->socket_fd >= 0) {
        close(client->socket_fd);
    }
    participant_disconnect(client->participant);
    client->socket_fd = -1;
    client->input_length = 0;
    client->input_started_ms = 0;
    client->connected_ms = 0;
    client->output_length = 0;
    client->output_offset = 0;
    client->output_failed = 0;
    client->input_closed = 0;
    client->participant = NULL;
}

