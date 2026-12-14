#ifndef AUCTION_STATE_H
#define AUCTION_STATE_H

#include "common.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define MAX_PARTICIPANTS 64U
#define MAX_AUCTION_ROOMS 32U
#define MAX_PARTICIPANTS_PER_ROOM 32U
#define DEFAULT_ONLINE_QUORUM 2U
#define NO_ROOM "-1"
#define AUCTION_ID_CAPACITY 8U
#define MAX_BID_HISTORY 128U
#define AUCTION_MIN_DURATION_MS UINT64_C(1000)
#define AUCTION_MAX_DURATION_MS UINT64_C(3600000)
#define AUCTION_DEFAULT_DURATION_MS UINT64_C(180000)
#define ROOM_DEFAULT_RECONNECT_GRACE_MS UINT64_C(30000)

#define PARTICIPANT_ID_CAPACITY 8U
#define SESSION_TOKEN_CAPACITY 33U
#define PARTICIPANT_NAME_CAPACITY 49U
#define ROOM_ID_CAPACITY 8U
#define ROOM_NAME_CAPACITY 65U

struct saved_auction_result {
    char room_id[ROOM_ID_CAPACITY];
    char auction_id[AUCTION_ID_CAPACITY];
    char winner_id[PARTICIPANT_ID_CAPACITY];
    int64_t price;
};

struct participant {
    char id[PARTICIPANT_ID_CAPACITY];
    char token[SESSION_TOKEN_CAPACITY];
    char name[PARTICIPANT_NAME_CAPACITY];
    bool connected;
    char current_room_id[ROOM_ID_CAPACITY];
    char pending_room_id[ROOM_ID_CAPACITY];
    struct saved_auction_result saved_result;
    struct saved_auction_result last_win;
};

struct auction_room {
    char id[ROOM_ID_CAPACITY];
    char name[ROOM_NAME_CAPACITY];
    char owner_id[PARTICIPANT_ID_CAPACITY];
    char participant_ids[MAX_PARTICIPANTS_PER_ROOM][PARTICIPANT_ID_CAPACITY];
    size_t participant_count;
    unsigned int online_quorum;
    bool ended;
    bool timer_active;
    bool warning_30_sent;
    bool warning_10_sent;
    uint64_t deadline_ms;
    bool reconnect_grace_active;
    uint64_t reconnect_grace_started_ms;
    char auction_id[AUCTION_ID_CAPACITY];
    unsigned int round_number;
    enum auction_status {
        AUCTION_WAITING = 0,
        AUCTION_RUNNING,
        AUCTION_ENDED
    } auction_status;
    int64_t starting_price;
    int64_t current_price;
    int64_t min_increment;
    char highest_bidder_id[PARTICIPANT_ID_CAPACITY];
    bool has_bid;
    struct bid_record {
        char participant_id[PARTICIPANT_ID_CAPACITY];
        int64_t amount;
        time_t timestamp;
    } bid_history[MAX_BID_HISTORY];
    size_t bid_count;
};

struct auction_state {
    struct participant participants[MAX_PARTICIPANTS];
    struct auction_room rooms[MAX_AUCTION_ROOMS];
    size_t participant_count;
    size_t room_count;
    uint32_t next_participant_number;
    uint32_t next_room_number;
};

enum state_result {
    STATE_OK = 0,
    STATE_INVALID_ARGUMENT,
    STATE_CAPACITY_REACHED,
    STATE_NOT_FOUND,
    STATE_TOKEN_MISMATCH,
    STATE_ALREADY_CONNECTED,
    STATE_DUPLICATE_NAME,
    STATE_NOT_IN_ROOM,
    STATE_ROOM_MISMATCH,
    STATE_ROOM_ENDED,
    STATE_ROOM_FULL,
    STATE_INTERNAL_ERROR
};

void auction_state_init(struct auction_state *state);

enum state_result participant_connect(struct auction_state *state,
                                      const char *name,
                                      struct participant **participant);
enum state_result participant_reconnect(struct auction_state *state,
                                        const char *participant_id,
                                        const char *token,
                                        struct participant **participant);
void participant_disconnect(struct participant *participant);
struct participant *find_participant(struct auction_state *state,
                                     const char *participant_id);

enum state_result auction_room_create(struct auction_state *state,
                                      const struct participant *owner,
                                      const char *name,
                                      struct auction_room **room);

const struct auction_room *auction_room_at(const struct auction_state *state,
                                           size_t index);

struct auction_room *auction_room_find(struct auction_state *state,
                                       const char *room_id);
const struct auction_room *auction_room_find_const(
    const struct auction_state *state, const char *room_id);
enum state_result auction_room_join(struct auction_state *state,
                                    struct participant *participant,
                                    const char *room_id);
enum state_result auction_room_leave(struct auction_state *state,
                                     struct participant *participant,
                                     const char *room_id);
size_t auction_room_online_count(const struct auction_state *state,
                                 const struct auction_room *room);
void auction_room_select_owner(struct auction_state *state,
                               struct auction_room *room);
bool auction_room_reopen(struct auction_room *room);
bool auction_room_release_offline_members(struct auction_state *state,
                                         struct auction_room *room,
                                         uint64_t now_ms, uint64_t grace_ms);

bool auction_room_timer_start(struct auction_room *room, uint64_t now_ms,
                              uint64_t duration_ms);
bool auction_room_timer_reset(struct auction_room *room, uint64_t now_ms,
                              uint64_t duration_ms);
uint64_t auction_room_remaining_ms(const struct auction_room *room,
                                   uint64_t now_ms);
bool auction_room_expire(struct auction_state *state, struct auction_room *room,
                         uint64_t now_ms);

#endif
