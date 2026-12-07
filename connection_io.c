#include "connection_io.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/socket.h>

int connection_set_nonblocking(int socket_fd)
{
    int flags = fcntl(socket_fd, F_GETFL, 0);
    int descriptor_flags;

    if (flags < 0 || fcntl(socket_fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return -1;
    }
    descriptor_flags = fcntl(socket_fd, F_GETFD, 0);
    if (descriptor_flags < 0 ||
        fcntl(socket_fd, F_SETFD, descriptor_flags | FD_CLOEXEC) < 0) {
        return -1;
    }
    return 0;
}

void connection_init(struct client_connection *client, int socket_fd,
                     uint64_t now_ms)
{
    memset(client, 0, sizeof(*client));
    client->socket_fd = socket_fd;
    client->connected_ms = now_ms;
}

size_t connection_pending_output(const struct client_connection *client)
{
    return client->output_length - client->output_offset;
}

int connection_backpressured(const struct client_connection *client)
{
    return connection_pending_output(client) >= OUTPUT_HIGH_WATER;
}

int connection_input_ready(const struct client_connection *client)
{
    struct message_header header;

    if (client->input_length < PROTOCOL_HEADER_SIZE) {
        return 0;
    }
    /* An invalid header is ready to be rejected, not kept waiting forever. */
    if (decode_header(client->input, &header) != PROTOCOL_OK) {
        return 1;
    }
    return client->input_length >= PROTOCOL_HEADER_SIZE + header.payload_length;
}

int connection_queue(struct client_connection *client,
                     const struct message_header *header, const void *payload,
                     uint64_t now_ms)
{
    uint8_t encoded[PROTOCOL_HEADER_SIZE];
    size_t pending = connection_pending_output(client);
    size_t frame_length;

    if (client->output_failed || header == NULL ||
        encode_header(header, encoded) != PROTOCOL_OK ||
        (header->payload_length != 0U && payload == NULL)) {
        return CONNECTION_ERROR;
    }
    frame_length = PROTOCOL_HEADER_SIZE + header->payload_length;
    if (frame_length > sizeof(client->output) - pending) {
        client->output_failed = 1;
        return CONNECTION_QUEUE_FULL;
    }
    if (pending == 0U) {
        client->output_progress_ms = now_ms;
    }
    if (client->output_offset != 0U) {
        memmove(client->output, client->output + client->output_offset, pending);
    }
    client->output_offset = 0U;
    client->output_length = pending;
    memcpy(client->output + pending, encoded, sizeof(encoded));
    if (header->payload_length != 0U) {
        memcpy(client->output + pending + sizeof(encoded), payload,
               header->payload_length);
    }
    client->output_length += frame_length;
    return CONNECTION_OK;
}

int connection_process_input(struct client_connection *client,
                             unsigned int *frames_left, uint64_t now_ms,
                             connection_message_handler handler, void *context)
{
    while (*frames_left != 0U && !connection_backpressured(client) &&
           client->input_length >= PROTOCOL_HEADER_SIZE) {
        struct message message;
        size_t frame_length;

        if (decode_header(client->input, &message.header) != PROTOCOL_OK) {
            return CONNECTION_INVALID_FRAME;
        }
        frame_length = PROTOCOL_HEADER_SIZE + message.header.payload_length;
        if (client->input_length < frame_length) {
            break;
        }
        if (message.header.payload_length != 0U) {
            memcpy(message.payload, client->input + PROTOCOL_HEADER_SIZE,
                   message.header.payload_length);
        }
        client->input_length -= frame_length;
        if (client->input_length != 0U) {
            memmove(client->input, client->input + frame_length,
                    client->input_length);
        }
        /* A new head frame gets its own timeout, rather than inheriting the
           first frame's timestamp across a stream of consecutive frames. */
        client->input_started_ms = client->input_length == 0U ? 0U : now_ms;
        (*frames_left)--;
        if (handler(client, &message, context) != PROTOCOL_OK ||
            client->output_failed) {
            return CONNECTION_HANDLER_ERROR;
        }
    }
    return CONNECTION_OK;
}

int connection_read(struct client_connection *client, unsigned int *frames_left,
                    uint64_t now_ms, connection_message_handler handler,
                    void *context)
{
    size_t bytes_left = IO_READ_BYTES_PER_TURN;
    unsigned int reads_left = IO_READ_CALLS_PER_TURN;
    int result = connection_process_input(client, frames_left, now_ms,
                                          handler, context);

    if (result != CONNECTION_OK) {
        return result;
    }
    while (reads_left != 0U && *frames_left != 0U && bytes_left != 0U &&
           !connection_backpressured(client)) {
        size_t available = sizeof(client->input) - client->input_length;
        ssize_t received;

        if (available == 0U) {
            return CONNECTION_ERROR;
        }
        if (available > bytes_left) {
            available = bytes_left;
        }
        reads_left--;
        received = recv(client->socket_fd, client->input + client->input_length,
                        available, MSG_DONTWAIT);
        if (received > 0) {
            if (client->input_length == 0U) {
                client->input_started_ms = now_ms;
            }
            client->input_length += (size_t)received;
            bytes_left -= (size_t)received;
            result = connection_process_input(client, frames_left, now_ms,
                                               handler, context);
            if (result != CONNECTION_OK) {
                return result;
            }
        } else if (received == 0) {
            return client->input_length == 0U ? CONNECTION_EOF
                                               : CONNECTION_TRUNCATED_FRAME;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return CONNECTION_OK;
        } else {
            return CONNECTION_ERROR;
        }
    }
    return CONNECTION_OK;
}

int connection_write(struct client_connection *client, size_t *bytes_left,
                     uint64_t now_ms)
{
    int was_backpressured = connection_backpressured(client);

    while (*bytes_left != 0U && connection_pending_output(client) != 0U) {
        size_t pending = connection_pending_output(client);
        ssize_t sent;

        if (pending > *bytes_left) {
            pending = *bytes_left;
        }
        sent = send(client->socket_fd, client->output + client->output_offset,
                    pending, MSG_DONTWAIT);
        if (sent > 0) {
            client->output_offset += (size_t)sent;
            client->output_progress_ms = now_ms;
            *bytes_left -= (size_t)sent;
        } else if (sent < 0 && errno == EINTR) {
            continue;
        } else if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else {
            return CONNECTION_ERROR;
        }
    }
    if (connection_pending_output(client) == 0U) {
        client->output_offset = 0U;
        client->output_length = 0U;
        client->output_progress_ms = 0U;
    }
    /* Give a partial frame time to finish once we resume reading its socket. */
    if (was_backpressured && !connection_backpressured(client) &&
        client->input_length != 0U && !connection_input_ready(client)) {
        client->input_started_ms = now_ms;
    }
    return CONNECTION_OK;
}

static uint64_t elapsed_ms(uint64_t now_ms, uint64_t since_ms)
{
    return now_ms >= since_ms ? now_ms - since_ms : 0U;
}

static int input_timeout_active(const struct client_connection *client)
{
    return client->input_length != 0U && !connection_backpressured(client) &&
           !connection_input_ready(client);
}

enum connection_timeout connection_timed_out(
    const struct client_connection *client, uint64_t now_ms)
{
    if (client->participant == NULL &&
        elapsed_ms(now_ms, client->connected_ms) >= AUTH_TIMEOUT_MS) {
        return CONNECTION_TIMEOUT_AUTH;
    }
    if (input_timeout_active(client) &&
        elapsed_ms(now_ms, client->input_started_ms) >= INPUT_STALL_TIMEOUT_MS) {
        return CONNECTION_TIMEOUT_INPUT;
    }
    if (connection_pending_output(client) != 0U &&
        elapsed_ms(now_ms, client->output_progress_ms) >= OUTPUT_STALL_TIMEOUT_MS) {
        return CONNECTION_TIMEOUT_OUTPUT;
    }
    return CONNECTION_TIMEOUT_NONE;
}

static int shorten_wait(int current, uint64_t now_ms, uint64_t since_ms,
                        uint64_t timeout_ms)
{
    uint64_t elapsed = elapsed_ms(now_ms, since_ms);
    uint64_t remaining = elapsed >= timeout_ms ? 0U : timeout_ms - elapsed;

    return remaining < (uint64_t)current ? (int)remaining : current;
}

int connection_wait_ms(const struct client_connection *client, uint64_t now_ms,
                       int maximum_wait_ms)
{
    int wait_ms = maximum_wait_ms;

    if (client->output_failed ||
        (!client->input_closed && !connection_backpressured(client) &&
         connection_input_ready(client))) {
        return 0;
    }
    if (client->participant == NULL) {
        wait_ms = shorten_wait(wait_ms, now_ms, client->connected_ms,
                               AUTH_TIMEOUT_MS);
    }
    if (input_timeout_active(client)) {
        wait_ms = shorten_wait(wait_ms, now_ms, client->input_started_ms,
                               INPUT_STALL_TIMEOUT_MS);
    }
    if (connection_pending_output(client) != 0U) {
        wait_ms = shorten_wait(wait_ms, now_ms, client->output_progress_ms,
                               OUTPUT_STALL_TIMEOUT_MS);
    }
    return wait_ms;
}
