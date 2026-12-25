#ifndef SERVER_INTERNAL_H
#define SERVER_INTERNAL_H

#include "auction_state.h"
#include "logger.h"
#include "protocol.h"

#include <stddef.h>
#include <stdint.h>

#define MAX_CLIENTS 64U
#define INPUT_BUFFER_SIZE (PROTOCOL_HEADER_SIZE + PROTOCOL_MAX_PAYLOAD) * 2U
#define OUTPUT_BUFFER_SIZE (PROTOCOL_HEADER_SIZE + PROTOCOL_MAX_PAYLOAD) * 8U
#define OUTPUT_STALL_TIMEOUT_MS UINT64_C(15000)
#define INPUT_STALL_TIMEOUT_MS UINT64_C(15000)
#define AUTH_TIMEOUT_MS UINT64_C(30000)

struct client_connection {
    int socket_fd;
    size_t input_length;
    uint64_t input_started_ms;
    uint64_t connected_ms;
    uint8_t input[INPUT_BUFFER_SIZE];
    size_t output_length;
    size_t output_offset;
    uint64_t output_progress_ms;
    uint8_t output[OUTPUT_BUFFER_SIZE];
    int output_failed;
    int input_closed;
    struct participant *participant;
};

extern struct logger server_logger;
extern struct client_connection *active_clients;
extern size_t *active_client_count;
extern uint64_t auction_duration_ms;

int monotonic_ms(uint64_t *value);
int send_payload(int socket_fd, uint8_t type, uint32_t request_id,
                 const void *payload, size_t payload_length);
int send_text(int socket_fd, uint8_t type, uint32_t request_id,
              const char *text);
int send_error(int socket_fd, uint32_t request_id, const char *code);
int payload_to_text(const struct message *message, char *destination,
                    size_t destination_capacity, int allow_empty,
                    int allow_pipe);
int send_room_list(int socket_fd, uint32_t request_id,
                   const struct auction_state *state);
int send_room_state(int socket_fd, uint32_t request_id,
                    const struct auction_room *room);
int send_session_state(int socket_fd, uint32_t request_id,
                       const struct participant *participant);
int send_auction_state(int socket_fd, uint32_t request_id,
                       const struct auction_room *room, uint64_t now);
int participant_in_room(const struct auction_room *room,
                        const char *participant_id);
int handle_connect(int socket_fd, const struct message *message,
                   struct auction_state *state,
                   struct participant **current_participant);
int handle_reconnect(int socket_fd, const struct message *message,
                     struct auction_state *state,
                     struct participant **current_participant,
                     struct client_connection *clients, size_t client_count);
int handle_join_room(int socket_fd, const struct message *message,
                     struct auction_state *state,
                     struct participant *participant);
int handle_leave_room(int socket_fd, const struct message *message,
                      struct auction_state *state,
                      struct participant *participant);
int handle_place_bid(int socket_fd, const struct message *message,
                     struct auction_state *state,
                     struct participant *participant,
                     struct client_connection *clients, size_t client_count);
void process_timers(struct auction_state *state, uint64_t now,
                    struct client_connection *clients, size_t client_count);
void send_timer_snapshot(struct client_connection *client,
                         struct auction_state *state, uint64_t now);

int read_client(struct client_connection *client, struct auction_state *state,
                struct client_connection *clients, size_t client_count);
int write_client(struct client_connection *client);
void close_client(struct client_connection *client);

#endif
