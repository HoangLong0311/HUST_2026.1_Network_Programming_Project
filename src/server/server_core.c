#include "server_internal.h"
#include "auction.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int monotonic_ms(uint64_t *value)
{
    struct timespec current;

    if (value == NULL || clock_gettime(CLOCK_MONOTONIC, &current) != 0 ||
        current.tv_sec < 0 ||
        (uint64_t)current.tv_sec > (UINT64_MAX - 999U) / 1000U) {
        return -1;
    }
    *value = (uint64_t)current.tv_sec * 1000U +
             (uint64_t)current.tv_nsec / 1000000U;
    return 0;
}

int send_payload(int socket_fd, uint8_t type, uint32_t request_id,
                        const void *payload, size_t payload_length)
{
    struct message_header header;
    struct client_connection *client = NULL;
    uint8_t encoded[PROTOCOL_HEADER_SIZE];
    size_t index;
    size_t pending;

    if (payload_length > PROTOCOL_MAX_PAYLOAD) {
        return PROTOCOL_ERROR;
    }
    header.magic = PROTOCOL_MAGIC;
    header.version = PROTOCOL_VERSION;
    header.type = type;
    header.request_id = request_id;
    header.payload_length = (uint32_t)payload_length;
    header.reserved = 0;
    if (encode_header(&header, encoded) != PROTOCOL_OK ||
        (payload_length != 0U && payload == NULL)) {
        return PROTOCOL_ERROR;
    }
    for (index = 0; index < *active_client_count; index++) {
        if (active_clients[index].socket_fd == socket_fd) {
            client = &active_clients[index];
            break;
        }
    }
    if (client == NULL || client->output_failed) {
        return PROTOCOL_ERROR;
    }
    pending = client->output_length - client->output_offset;
    if (PROTOCOL_HEADER_SIZE + payload_length > sizeof(client->output) - pending) {
        client->output_failed = 1;
        logger_event(&server_logger, "WARN", "client output queue full");
        return PROTOCOL_ERROR;
    }
    /* Track when a newly non-empty queue began waiting for socket progress. */
    if (pending == 0U && monotonic_ms(&client->output_progress_ms) != 0) {
        client->output_failed = 1;
        return PROTOCOL_ERROR;
    }
    if (client->output_offset != 0U) {
        memmove(client->output, client->output + client->output_offset, pending);
        client->output_offset = 0;
        client->output_length = pending;
    }
    memcpy(client->output + client->output_length, encoded, sizeof(encoded));
    client->output_length += sizeof(encoded);
    if (payload_length != 0U) {
        memcpy(client->output + client->output_length, payload, payload_length);
        client->output_length += payload_length;
    }
    logger_message(&server_logger, "SEND", &header, payload);
    return PROTOCOL_OK;
}

int send_text(int socket_fd, uint8_t type, uint32_t request_id,
                     const char *text)
{
    return send_payload(socket_fd, type, request_id, text, strlen(text));
}

int send_error(int socket_fd, uint32_t request_id, const char *code)
{
    return send_text(socket_fd, MSG_ERROR, request_id, code);
}

static int send_join_failure(int socket_fd, uint32_t request_id,
                             const struct participant *participant,
                             const char *room_id, const char *reason)
{
    char payload[128];
    char event[160];
    int written;

    written = snprintf(payload, sizeof(payload), "FAIL|%s", reason);
    if (written < 0 || (size_t)written >= sizeof(payload)) {
        return PROTOCOL_ERROR;
    }
    if (participant == NULL) {
        (void)snprintf(event, sizeof(event),
                       "[JOIN FAILED] UNKNOWN %s %s",
                       reason, room_id == NULL ? "-" : room_id);
    } else {
        (void)snprintf(event, sizeof(event),
                        "[JOIN FAILED] %s %s %s",
                        participant->id, reason,
                        room_id == NULL ? "-" : room_id);
    }
    logger_event(&server_logger, "INFO", event);
    return send_text(socket_fd, MSG_JOIN_RESULT, request_id, payload);
}

int payload_to_text(const struct message *message, char *destination,
                           size_t destination_capacity, int allow_empty,
                           int allow_pipe)
{
    uint32_t index;

    if (message == NULL || destination == NULL || destination_capacity == 0 ||
        message->header.payload_length >= destination_capacity ||
        (!allow_empty && message->header.payload_length == 0)) {
        return -1;
    }

    for (index = 0; index < message->header.payload_length; index++) {
        uint8_t byte = message->payload[index];

        if (byte < 0x20U || byte > 0x7eU ||
            (!allow_pipe && byte == (uint8_t)'|')) {
            return -1;
        }
    }

    memcpy(destination, message->payload, message->header.payload_length);
    destination[message->header.payload_length] = '\0';
    return 0;
}

static int parse_reconnect(const struct message *message,
                           char participant_id[PARTICIPANT_ID_CAPACITY],
                           char token[SESSION_TOKEN_CAPACITY])
{
    char value[PARTICIPANT_ID_CAPACITY + SESSION_TOKEN_CAPACITY];
    char *separator;
    size_t participant_id_length;
    size_t token_length;

    if (payload_to_text(message, value, sizeof(value), 0, 1) != 0) {
        return -1;
    }
    separator = strchr(value, '|');
    if (separator == NULL || separator == value || separator[1] == '\0' ||
        strchr(separator + 1, '|') != NULL) {
        return -1;
    }

    *separator = '\0';
    participant_id_length = strlen(value);
    token_length = strlen(separator + 1);
    if (participant_id_length >= PARTICIPANT_ID_CAPACITY ||
        token_length >= SESSION_TOKEN_CAPACITY) {
        return -1;
    }
    memcpy(participant_id, value, participant_id_length + 1U);
    memcpy(token, separator + 1, token_length + 1U);
    return 0;
}

static int send_participant_result(int socket_fd, uint8_t type,
                                   uint32_t request_id,
                                   const struct participant *participant)
{
    char payload[PROTOCOL_MAX_PAYLOAD];
    int written = snprintf(payload, sizeof(payload), "OK|%s|%s",
                           participant->id, participant->token);

    if (written < 0 || (size_t)written >= sizeof(payload)) {
        return PROTOCOL_ERROR;
    }
    return send_text(socket_fd, type, request_id, payload);
}

int send_room_list(int socket_fd, uint32_t request_id,
                          const struct auction_state *state)
{
    char payload[PROTOCOL_MAX_PAYLOAD];
    size_t used = 0;
    size_t index;

    for (index = 0; index < state->room_count; index++) {
        const struct auction_room *room = auction_room_at(state, index);
        int written;

        if (room == NULL) {
            return PROTOCOL_ERROR;
        }
        written = snprintf(payload + used, sizeof(payload) - used, "%s|%s\n",
                           room->id, room->name);
        if (written < 0 || (size_t)written >= sizeof(payload) - used) {
            return PROTOCOL_ERROR;
        }
        used += (size_t)written;
    }

    return send_payload(socket_fd, MSG_ROOM_LIST, request_id, payload, used);
}

int send_room_state(int socket_fd, uint32_t request_id,
                           const struct auction_room *room)
{
    char payload[PROTOCOL_MAX_PAYLOAD];
    size_t used;
    size_t index;
    int written;

    if (room == NULL) {
        return PROTOCOL_ERROR;
    }
    written = snprintf(payload, sizeof(payload), "%s|%s|%s|",
                       room->id, room->name,
                       room->ended ? "ENDED" : "OPEN");
    if (written < 0 || (size_t)written >= sizeof(payload)) {
        return PROTOCOL_ERROR;
    }
    used = (size_t)written;
    for (index = 0; index < room->participant_count; index++) {
        written = snprintf(payload + used, sizeof(payload) - used,
                           "%s%s", index == 0U ? "" : ",",
                           room->participant_ids[index]);
        if (written < 0 || (size_t)written >= sizeof(payload) - used) {
            return PROTOCOL_ERROR;
        }
        used += (size_t)written;
    }
    written = snprintf(payload + used, sizeof(payload) - used,
                       "|%zu", room->participant_count);
    if (written < 0 || (size_t)written >= sizeof(payload) - used) {
        return PROTOCOL_ERROR;
    }
    used += (size_t)written;
    return send_payload(socket_fd, MSG_ROOM_STATE, request_id, payload, used);
}

int send_session_state(int socket_fd, uint32_t request_id,
                              const struct participant *participant)
{
    char payload[ROOM_ID_CAPACITY + 3U];
    int written;

    if (participant == NULL) {
        return send_error(socket_fd, request_id, "NOT_CONNECTED");
    }
    written = snprintf(payload, sizeof(payload), "OK|%s",
                       participant->current_room_id);
    if (written < 0 || (size_t)written >= sizeof(payload)) {
        return PROTOCOL_ERROR;
    }
    return send_payload(socket_fd, MSG_SESSION_STATE, request_id,
                        payload, (size_t)written);
}

static const char *auction_status_text(const struct auction_room *room)
{
    if (room->auction_status == AUCTION_ENDED || room->ended) {
        return "ENDED";
    }
    if (room->auction_status == AUCTION_RUNNING && room->timer_active) {
        return "RUNNING";
    }
    return "WAITING";
}

int send_auction_state(int socket_fd, uint32_t request_id,
                              const struct auction_room *room,
                              uint64_t now)
{
    char payload[256];
    const char *leader;
    uint64_t remaining;
    int written;

    if (room == NULL) {
        return PROTOCOL_ERROR;
    }
    leader = room->has_bid ? room->highest_bidder_id : NO_ROOM;
    remaining = room->timer_active
                    ? auction_room_remaining_ms(room, now)
                    : 0U;
    written = snprintf(payload, sizeof(payload),
                       "%s|%s|%s|%" PRId64 "|%s|%" PRIu64
                       "|%" PRId64 "|%" PRId64 "|%zu",
                       room->id, room->auction_id,
                       auction_status_text(room), room->current_price,
                       leader, remaining, room->starting_price,
                       room->min_increment, room->bid_count);
    if (written < 0 || (size_t)written >= sizeof(payload)) {
        return PROTOCOL_ERROR;
    }
    return send_payload(socket_fd, MSG_AUCTION_STATE, request_id,
                        payload, (size_t)written);
}

int handle_connect(int socket_fd, const struct message *message,
                          struct auction_state *state,
                          struct participant **current_participant)
{
    char name[PARTICIPANT_NAME_CAPACITY];
    struct participant *participant;
    enum state_result result;

    if (*current_participant != NULL) {
        return send_error(socket_fd, message->header.request_id,
                          "ALREADY_CONNECTED");
    }
    if (payload_to_text(message, name, sizeof(name), 1, 0) != 0) {
        return send_error(socket_fd, message->header.request_id,
                          "INVALID_PARTICIPANT_NAME");
    }

    result = participant_connect(state, name, &participant);
    if (result == STATE_CAPACITY_REACHED) {
        return send_error(socket_fd, message->header.request_id,
                          "PARTICIPANT_LIMIT_REACHED");
    }
    if (result == STATE_INTERNAL_ERROR) {
        return send_error(socket_fd, message->header.request_id,
                          "INTERNAL_ERROR");
    }
    if (result != STATE_OK) {
        return send_error(socket_fd, message->header.request_id,
                          "INVALID_PARTICIPANT_NAME");
    }

    *current_participant = participant;
    return send_participant_result(socket_fd, MSG_CONNECT_RESULT,
                                   message->header.request_id, participant);
}

int handle_reconnect(int socket_fd, const struct message *message,
                            struct auction_state *state,
                            struct participant **current_participant,
                            struct client_connection *clients,
                            size_t client_count)
{
    char participant_id[PARTICIPANT_ID_CAPACITY];
    char token[SESSION_TOKEN_CAPACITY];
    struct participant *participant;
    enum state_result result;

    if (*current_participant != NULL) {
        return send_error(socket_fd, message->header.request_id,
                          "ALREADY_CONNECTED");
    }
    if (parse_reconnect(message, participant_id, token) != 0) {
        return send_error(socket_fd, message->header.request_id,
                          "INVALID_RECONNECT");
    }

    result = participant_reconnect(state, participant_id, token, &participant);
    if (result == STATE_ALREADY_CONNECTED && participant != NULL) {
        size_t index;
        char event[160];

        /* A valid bearer token may replace a stale/half-open socket. Detach the
           old connection first so its later close cannot mark the new session
           disconnected. */
        for (index = 0; index < client_count; index++) {
            if (clients[index].socket_fd != socket_fd &&
                clients[index].participant == participant) {
                clients[index].participant = NULL;
                clients[index].output_failed = 1;
            }
        }
        participant_disconnect(participant);
        result = participant_reconnect(state, participant_id, token,
                                       &participant);
        (void)snprintf(event, sizeof(event),
                       "[RECONNECT TAKEOVER] %s replaced previous socket",
                       participant_id);
        logger_event(&server_logger, "INFO", event);
    }
    switch (result) {
    case STATE_OK:
        *current_participant = participant;
        return send_participant_result(socket_fd, MSG_RECONNECT_RESULT,
                                       message->header.request_id, participant);
    case STATE_NOT_FOUND:
    case STATE_TOKEN_MISMATCH:
        return send_error(socket_fd, message->header.request_id,
                          "INVALID_RECONNECT");
    case STATE_ALREADY_CONNECTED:
        return send_error(socket_fd, message->header.request_id,
                          "ALREADY_CONNECTED");
    case STATE_INTERNAL_ERROR:
        return send_error(socket_fd, message->header.request_id,
                          "INTERNAL_ERROR");
    default:
        return send_error(socket_fd, message->header.request_id,
                          "INVALID_RECONNECT");
    }
}

int handle_join_room(int socket_fd, const struct message *message,
                            struct auction_state *state,
                            struct participant *current_participant)
{
    char room_id[ROOM_ID_CAPACITY];
    struct auction_room *room;
    enum state_result result;

    if (current_participant == NULL) {
        return send_text(socket_fd, MSG_JOIN_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    }
    if (payload_to_text(message, room_id, sizeof(room_id), 0, 0) != 0 ||
        strlen(room_id) < 4U) {
        return send_text(socket_fd, MSG_JOIN_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    }

    result = auction_room_join(state, current_participant, room_id);
    switch (result) {
    case STATE_NOT_FOUND:
        return send_join_failure(socket_fd, message->header.request_id,
                                 current_participant, room_id,
                                 "ROOM_NOT_FOUND");
    case STATE_ALREADY_CONNECTED:
        return send_join_failure(socket_fd, message->header.request_id,
                                 current_participant, room_id,
                                 "ALREADY_IN_ROOM");
    case STATE_ROOM_ENDED:
        return send_join_failure(socket_fd, message->header.request_id,
                                 current_participant, room_id,
                                 "ROOM_ENDED");
    case STATE_ROOM_FULL:
        return send_join_failure(socket_fd, message->header.request_id,
                                 current_participant, room_id,
                                 "ROOM_FULL");
    case STATE_INVALID_ARGUMENT:
        return send_text(socket_fd, MSG_JOIN_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    case STATE_INTERNAL_ERROR:
        return send_text(socket_fd, MSG_JOIN_RESULT,
                         message->header.request_id, "FAIL|SERVER_ERROR");
    default:
        break;
    }

    if (result != STATE_OK) {
        return send_text(socket_fd, MSG_JOIN_RESULT,
                         message->header.request_id, "FAIL|SERVER_ERROR");
    }
    room = auction_room_find(state, room_id);
    if (room == NULL) {
        return PROTOCOL_ERROR;
    }
    {
        char joined_payload[ROOM_ID_CAPACITY + 3U];
        int written = snprintf(joined_payload, sizeof(joined_payload),
                               "OK|%s", room_id);
        if (written < 0 || (size_t)written >= sizeof(joined_payload)) {
            return PROTOCOL_ERROR;
        }
        if (send_text(socket_fd, MSG_JOIN_RESULT, message->header.request_id,
                      joined_payload) != PROTOCOL_OK) {
            return PROTOCOL_ERROR;
        }
    }
    {
        char event[128];
        (void)snprintf(event, sizeof(event), "[JOIN] %s joined %s",
                       current_participant->id, room_id);
        logger_event(&server_logger, "INFO", event);
    }
    return send_room_state(socket_fd, message->header.request_id, room);
}

int handle_leave_room(int socket_fd, const struct message *message,
                             struct auction_state *state,
                             struct participant *current_participant)
{
    char room_id[ROOM_ID_CAPACITY];
    enum state_result result;

    if (current_participant == NULL) {
        return send_text(socket_fd, MSG_LEAVE_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    }
    if (payload_to_text(message, room_id, sizeof(room_id), 0, 0) != 0 ||
        strlen(room_id) < 4U) {
        return send_text(socket_fd, MSG_LEAVE_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    }

    result = auction_room_leave(state, current_participant, room_id);
    switch (result) {
    case STATE_NOT_IN_ROOM:
        {
            char event[128];
            (void)snprintf(event, sizeof(event),
                           "[LEAVE FAILED] %s NOT_IN_ROOM",
                           current_participant->id);
            logger_event(&server_logger, "INFO", event);
            return send_text(socket_fd, MSG_LEAVE_RESULT,
                             message->header.request_id,
                             "FAIL|NOT_IN_ROOM");
        }
    case STATE_ROOM_MISMATCH:
        {
            char event[128];
            (void)snprintf(event, sizeof(event),
                           "[LEAVE FAILED] %s ROOM_MISMATCH %s",
                           current_participant->id, room_id);
            logger_event(&server_logger, "INFO", event);
            return send_text(socket_fd, MSG_LEAVE_RESULT,
                             message->header.request_id,
                             "FAIL|ROOM_MISMATCH");
        }
    case STATE_INVALID_ARGUMENT:
        return send_text(socket_fd, MSG_LEAVE_RESULT,
                         message->header.request_id,
                         "FAIL|INVALID_PARTICIPANT");
    case STATE_INTERNAL_ERROR:
        return send_text(socket_fd, MSG_LEAVE_RESULT,
                         message->header.request_id, "FAIL|SERVER_ERROR");
    default:
        break;
    }
    if (result != STATE_OK) {
        return send_text(socket_fd, MSG_LEAVE_RESULT,
                         message->header.request_id, "FAIL|SERVER_ERROR");
    }

    {
        char left_payload[ROOM_ID_CAPACITY + 3U];
        const struct auction_room *room;
        int written = snprintf(left_payload, sizeof(left_payload),
                               "OK|%s", room_id);
        if (written < 0 || (size_t)written >= sizeof(left_payload)) {
            return PROTOCOL_ERROR;
        }
        if (send_text(socket_fd, MSG_LEAVE_RESULT, message->header.request_id,
                      left_payload) != PROTOCOL_OK) {
            return PROTOCOL_ERROR;
        }
        {
            char event[128];
            (void)snprintf(event, sizeof(event), "[LEAVE] %s left %s",
                           current_participant->id, room_id);
            logger_event(&server_logger, "INFO", event);
        }
        room = auction_room_find_const(state, room_id);
        if (room != NULL) {
            return send_room_state(socket_fd, message->header.request_id, room);
        }
    }
    return PROTOCOL_OK;
}

