#ifndef CLIENT_INTERNAL_H
#define CLIENT_INTERNAL_H

#include "auction_state.h"
#include "logger.h"
#include "protocol.h"

#include <stddef.h>
#include <stdint.h>

extern struct logger client_logger;
extern char current_auction_id[AUCTION_ID_CAPACITY];
extern char current_participant_id[PARTICIPANT_ID_CAPACITY];
extern char current_item_name[ROOM_NAME_CAPACITY];
extern char current_room_id[ROOM_ID_CAPACITY];
extern uint64_t countdown_deadline_ms;
extern uint64_t countdown_last_displayed;
extern int countdown_active;

int is_safe_text(const char *text, size_t maximum_length, int allow_empty);
void update_countdown_from_message(const struct message *message);
void print_countdown_if_changed(void);
void client_print_payload(const struct message *message);

int exchange_request(int socket_fd, uint8_t type, uint32_t request_id,
                     const void *payload, size_t payload_length,
                     uint8_t expected_type, const char *label);
int receive_response(int socket_fd, uint32_t request_id,
                     uint8_t expected_type, const char *label);
int exchange_request_copy(int socket_fd, uint8_t type, uint32_t request_id,
                          const void *payload, size_t payload_length,
                          uint8_t expected_type, const char *label,
                          char *response, size_t response_capacity);
int request_auction_state(int socket_fd, uint32_t request_id,
                          const char *room_id);
int synchronize_session(int socket_fd, uint32_t *request_id,
                        char current_room_id[ROOM_ID_CAPACITY]);
int read_live_line(int socket_fd, char *text, size_t capacity);

#endif
