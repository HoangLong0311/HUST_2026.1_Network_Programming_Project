#include "auction_state.h"
#include "connection_io.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static struct participant authenticated;

struct handler_state {
    unsigned int count;
    int queue_response;
};

static int handle_message(struct client_connection *client,
                           const struct message *message, void *context)
{
    struct handler_state *state = context;
    struct message_header response = message->header;

    state->count++;
    assert(message->header.request_id == state->count);
    if (state->queue_response) {
        response.type = MSG_ROOM_LIST;
        response.payload_length = 2U;
        assert(connection_queue(client, &response, "OK", 1000U) == CONNECTION_OK);
    }
    return PROTOCOL_OK;
}

static void setup_pair(struct client_connection *client, int sockets[2])
{
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
    assert(connection_set_nonblocking(sockets[0]) == 0);
    assert(connection_set_nonblocking(sockets[1]) == 0);
    connection_init(client, sockets[0], 100U);
    client->participant = &authenticated;
}

static size_t make_frame(uint8_t *wire, uint32_t id, const char *payload)
{
    struct message_header header = {
        PROTOCOL_MAGIC, PROTOCOL_VERSION, MSG_LIST_ROOMS, id,
        (uint32_t)strlen(payload), 0U
    };
    assert(encode_header(&header, wire) == PROTOCOL_OK);
    memcpy(wire + PROTOCOL_HEADER_SIZE, payload, header.payload_length);
    return PROTOCOL_HEADER_SIZE + header.payload_length;
}

static void test_nonblocking_and_frame_timeout_epoch(void)
{
    struct client_connection client;
    struct handler_state state = {0};
    uint8_t wire[PROTOCOL_HEADER_SIZE * 2U + 1U];
    unsigned int budget = IO_FRAMES_PER_TURN;
    int sockets[2];

    setup_pair(&client, sockets);
    assert(fcntl(sockets[0], F_GETFL, 0) & O_NONBLOCK);
    assert(fcntl(sockets[0], F_GETFD, 0) & FD_CLOEXEC);
    assert(connection_set_nonblocking(-1) < 0);
    make_frame(wire, 1U, "x");
    make_frame(wire + PROTOCOL_HEADER_SIZE + 1U, 2U, "");
    assert(send(sockets[1], wire, 1U, 0) == 1);
    assert(connection_read(&client, &budget, 1000U, handle_message, &state) == 0);
    assert(client.input_started_ms == 1000U && state.count == 0U);
    assert(connection_timed_out(&client, 15999U) == CONNECTION_TIMEOUT_NONE);
    assert(connection_wait_ms(&client, 15999U, 250) == 1);
    /* Complete the first frame just before its timeout and begin a new one. */
    assert(send(sockets[1], wire + 1U, PROTOCOL_HEADER_SIZE + 1U, 0) ==
           PROTOCOL_HEADER_SIZE + 1U);
    assert(connection_read(&client, &budget, 15999U, handle_message, &state) == 0);
    assert(state.count == 1U && client.input_length == 1U);
    assert(client.input_started_ms == 15999U);
    assert(connection_timed_out(&client, 16000U) == CONNECTION_TIMEOUT_NONE);
    assert(connection_timed_out(&client, 30999U) == CONNECTION_TIMEOUT_INPUT);
    close(sockets[0]);
    close(sockets[1]);
}

static void test_budget_and_buffered_work(void)
{
    struct client_connection client;
    struct handler_state state = {0};
    uint8_t wire[PROTOCOL_HEADER_SIZE * IO_FRAMES_PER_TURN * 2U];
    unsigned int index, budget = IO_FRAMES_PER_TURN;
    int sockets[2];

    setup_pair(&client, sockets);
    for (index = 0U; index < IO_FRAMES_PER_TURN * 2U; index++) {
        make_frame(wire + index * PROTOCOL_HEADER_SIZE, index + 1U, "");
    }
    assert(send(sockets[1], wire, sizeof(wire), 0) == (ssize_t)sizeof(wire));
    assert(connection_read(&client, &budget, 1000U, handle_message, &state) == 0);
    assert(state.count == IO_FRAMES_PER_TURN && budget == 0U);
    assert(connection_input_ready(&client));
    assert(connection_wait_ms(&client, 1000U, 250) == 0);
    /* Buffered complete requests are work, not a stalled partial frame. */
    assert(connection_timed_out(&client, 20000U) == CONNECTION_TIMEOUT_NONE);
    budget = IO_FRAMES_PER_TURN;
    assert(connection_process_input(&client, &budget, 20000U,
                                     handle_message, &state) == 0);
    assert(state.count == IO_FRAMES_PER_TURN * 2U);
    assert(client.input_length == 0U && !connection_input_ready(&client));
    close(sockets[0]);
    close(sockets[1]);
}

static void test_invalid_and_truncated_frames(void)
{
    struct client_connection client;
    struct handler_state state = {0};
    uint8_t wire[PROTOCOL_HEADER_SIZE];
    unsigned int budget = IO_FRAMES_PER_TURN;
    int sockets[2];

    setup_pair(&client, sockets);
    make_frame(wire, 1U, "");
    wire[0] = 0U;
    assert(send(sockets[1], wire, sizeof(wire), 0) == (ssize_t)sizeof(wire));
    assert(connection_read(&client, &budget, 1000U, handle_message, &state) ==
           CONNECTION_INVALID_FRAME);
    assert(state.count == 0U);
    close(sockets[0]);
    close(sockets[1]);

    setup_pair(&client, sockets);
    assert(send(sockets[1], wire, 5U, 0) == 5);
    assert(shutdown(sockets[1], SHUT_WR) == 0);
    assert(connection_read(&client, &budget, 1000U, handle_message, &state) ==
           CONNECTION_TRUNCATED_FRAME);
    close(sockets[0]);
    close(sockets[1]);
}

static void test_half_close_preserves_responses(void)
{
    struct client_connection client;
    struct handler_state state = {0U, 1};
    uint8_t wire[PROTOCOL_HEADER_SIZE * 3U];
    uint8_t received[(PROTOCOL_HEADER_SIZE + 2U) * 3U];
    unsigned int index, budget = IO_FRAMES_PER_TURN;
    size_t write_budget = IO_WRITE_BYTES_PER_TURN;
    int sockets[2];

    setup_pair(&client, sockets);
    for (index = 0U; index < 3U; index++) {
        make_frame(wire + index * PROTOCOL_HEADER_SIZE, index + 1U, "");
    }
    assert(send(sockets[1], wire, sizeof(wire), 0) == (ssize_t)sizeof(wire));
    assert(shutdown(sockets[1], SHUT_WR) == 0);
    assert(connection_read(&client, &budget, 1000U, handle_message, &state) ==
           CONNECTION_EOF);
    assert(state.count == 3U && connection_pending_output(&client) == sizeof(received));
    assert(connection_write(&client, &write_budget, 1001U) == CONNECTION_OK);
    assert(recv(sockets[1], received, sizeof(received), 0) == (ssize_t)sizeof(received));
    assert(connection_pending_output(&client) == 0U);
    close(sockets[0]);
    close(sockets[1]);
}

static void test_backpressure_and_queue_overflow(void)
{
    struct client_connection client;
    struct handler_state state = {0};
    uint8_t payload[PROTOCOL_MAX_PAYLOAD] = {0};
    struct message_header header = {
        PROTOCOL_MAGIC, PROTOCOL_VERSION, MSG_ROOM_LIST, 1U,
        sizeof(payload), 0U
    };
    unsigned int index, budget = IO_FRAMES_PER_TURN;
    size_t write_budget = MAX_FRAME_SIZE;
    int sockets[2];

    setup_pair(&client, sockets);
    for (index = 0U; index < 4U; index++) {
        assert(connection_queue(&client, &header, payload, 1000U) == 0);
    }
    client.input_length = make_frame(client.input, 1U, "");
    assert(connection_backpressured(&client));
    assert(connection_process_input(&client, &budget, 1001U,
                                     handle_message, &state) == 0);
    assert(state.count == 0U && budget == IO_FRAMES_PER_TURN);
    assert(connection_wait_ms(&client, 1001U, 250) == 250);
    assert(connection_write(&client, &write_budget, 1002U) == 0);
    assert(!connection_backpressured(&client));
    assert(connection_process_input(&client, &budget, 1002U,
                                     handle_message, &state) == 0);
    assert(state.count == 1U);
    close(sockets[0]);
    close(sockets[1]);

    setup_pair(&client, sockets);
    for (index = 0U; index < 8U; index++) {
        assert(connection_queue(&client, &header, payload, 1000U) == 0);
    }
    assert(connection_pending_output(&client) == OUTPUT_BUFFER_SIZE);
    assert(connection_queue(&client, &header, payload, 1001U) == CONNECTION_QUEUE_FULL);
    assert(client.output_failed && connection_wait_ms(&client, 1001U, 250) == 0);
    assert(connection_pending_output(&client) == OUTPUT_BUFFER_SIZE);
    close(sockets[0]);
    close(sockets[1]);
}

static void test_partial_write_eagain_and_compaction(void)
{
    struct client_connection client;
    uint8_t payload[PROTOCOL_MAX_PAYLOAD];
    uint8_t expected[OUTPUT_BUFFER_SIZE], actual[OUTPUT_BUFFER_SIZE];
    struct message_header header = {
        PROTOCOL_MAGIC, PROTOCOL_VERSION, MSG_ROOM_LIST, 1U,
        sizeof(payload), 0U
    };
    size_t expected_length, used = 0U, budget;
    unsigned int index, attempt;
    int sockets[2], small_buffer = 1024;

    memset(payload, 0x5a, sizeof(payload));
    setup_pair(&client, sockets);
    assert(setsockopt(sockets[0], SOL_SOCKET, SO_SNDBUF,
                      &small_buffer, sizeof(small_buffer)) == 0);
    for (index = 0U; index < 6U; index++) {
        header.request_id = index + 1U;
        assert(connection_queue(&client, &header, payload, 1000U) == 0);
    }
    expected_length = client.output_length;
    memcpy(expected, client.output, expected_length);
    budget = IO_WRITE_BYTES_PER_TURN;
    assert(connection_write(&client, &budget, 2000U) == 0);
    assert(client.output_offset > 0U && connection_pending_output(&client) > 0U);
    budget = IO_WRITE_BYTES_PER_TURN;
    assert(connection_write(&client, &budget, 3000U) == 0);
    assert(budget == IO_WRITE_BYTES_PER_TURN); /* socket is really at EAGAIN */
    assert(client.output_progress_ms == 2000U);
    header.request_id = 7U;
    assert(connection_queue(&client, &header, payload, 3000U) == 0);
    assert(client.output_offset == 0U && client.output_progress_ms == 2000U);
    assert(encode_header(&header, expected + expected_length) == PROTOCOL_OK);
    memcpy(expected + expected_length + PROTOCOL_HEADER_SIZE,
           payload, sizeof(payload));
    expected_length += MAX_FRAME_SIZE;
    for (attempt = 0U; attempt < 64U && used < expected_length; attempt++) {
        ssize_t count;
        while ((count = recv(sockets[1], actual + used,
                              expected_length - used, 0)) > 0) {
            used += (size_t)count;
            if (used == expected_length) break;
        }
        budget = IO_WRITE_BYTES_PER_TURN;
        assert(connection_write(&client, &budget, 4000U + attempt) == 0);
    }
    assert(used == expected_length);
    assert(memcmp(actual, expected, expected_length) == 0);
    assert(connection_pending_output(&client) == 0U);
    close(sockets[0]);
    close(sockets[1]);
}

static void test_auth_and_output_timeout_boundaries(void)
{
    struct client_connection client;
    struct message_header header = {
        PROTOCOL_MAGIC, PROTOCOL_VERSION, MSG_ROOM_LIST, 1U, 2U, 0U
    };
    size_t budget = 1U;
    int sockets[2];

    setup_pair(&client, sockets);
    client.participant = NULL;
    assert(connection_timed_out(&client, 30099U) == CONNECTION_TIMEOUT_NONE);
    assert(connection_wait_ms(&client, 30099U, 250) == 1);
    assert(connection_timed_out(&client, 30100U) == CONNECTION_TIMEOUT_AUTH);
    client.participant = &authenticated;
    assert(connection_timed_out(&client, 1000000U) == CONNECTION_TIMEOUT_NONE);
    assert(connection_queue(&client, &header, "OK", 1000U) == 0);
    assert(connection_timed_out(&client, 15999U) == CONNECTION_TIMEOUT_NONE);
    assert(connection_timed_out(&client, 16000U) == CONNECTION_TIMEOUT_OUTPUT);
    assert(connection_write(&client, &budget, 10000U) == 0 && budget == 0U);
    assert(connection_timed_out(&client, 24999U) == CONNECTION_TIMEOUT_NONE);
    assert(connection_timed_out(&client, 25000U) == CONNECTION_TIMEOUT_OUTPUT);
    close(sockets[0]);
    close(sockets[1]);
}

static void test_backpressure_does_not_expire_partial_input(void)
{
    struct client_connection client;
    struct handler_state state = {0};
    uint8_t wire[PROTOCOL_HEADER_SIZE];
    uint8_t payload[PROTOCOL_MAX_PAYLOAD] = {0};
    const struct message_header header = {
        PROTOCOL_MAGIC, PROTOCOL_VERSION, MSG_ROOM_LIST, 1U, sizeof(payload), 0U
    };
    unsigned int frames_left = IO_FRAMES_PER_TURN;
    size_t write_budget = 1U;
    int sockets[2];

    setup_pair(&client, sockets);
    make_frame(wire, 1U, "");
    assert(send(sockets[1], wire, 1U, 0) == 1);
    assert(connection_read(&client, &frames_left, 1000U, handle_message, &state) == 0);
    for (size_t pending = 0U; pending < OUTPUT_HIGH_WATER; pending += MAX_FRAME_SIZE) {
        assert(connection_queue(&client, &header, payload, 2000U) == 0);
    }
    assert(connection_backpressured(&client));
    assert(connection_timed_out(&client, 16000U) == CONNECTION_TIMEOUT_NONE);
    assert(connection_wait_ms(&client, 16000U, 250) == 250);
    assert(connection_timed_out(&client, 17000U) == CONNECTION_TIMEOUT_OUTPUT);
    assert(connection_write(&client, &write_budget, 16000U) == 0);
    assert(!connection_backpressured(&client));
    assert(connection_timed_out(&client, 16000U) == CONNECTION_TIMEOUT_NONE);
    assert(send(sockets[1], wire + 1U, sizeof(wire) - 1U, 0) ==
           (ssize_t)(sizeof(wire) - 1U));
    assert(connection_read(&client, &frames_left, 16001U, handle_message, &state) == 0);
    assert(state.count == 1U && client.input_length == 0U);
    close(sockets[0]);
    close(sockets[1]);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    alarm(15);
    test_nonblocking_and_frame_timeout_epoch();
    test_budget_and_buffered_work();
    test_invalid_and_truncated_frames();
    test_half_close_preserves_responses();
    test_backpressure_and_queue_overflow();
    test_partial_write_eagain_and_compaction();
    test_auth_and_output_timeout_boundaries();
    test_backpressure_does_not_expire_partial_input();
    alarm(0);
    puts("connection I/O tests passed (8 scenarios)");
    return 0;
}
