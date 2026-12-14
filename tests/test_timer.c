#include "auction.h"
#include "auction_state.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void test_deadline_and_one_time_expiry(void)
{
    struct auction_state state;
    struct auction_room *room;
    int64_t minimum;

    auction_state_init(&state);
    room = auction_room_find(&state, "R001");
    assert(room != NULL);
    assert(room->auction_status == AUCTION_WAITING);
    assert(auction_room_remaining_ms(room, 1000U) == 0U);
    assert(auction_room_timer_start(room, 1000U, 5000U));
    assert(auction_room_remaining_ms(room, 1000U) == 5000U);
    assert(auction_room_remaining_ms(room, 5999U) == 1U);
    assert(!auction_room_expire(&state, room, 5999U));
    assert(!room->warning_30_sent);
    assert(!room->warning_10_sent);
    assert(auction_place_bid(room, "P001", 100000, &minimum) == AUCTION_BID_OK);
    assert(auction_room_remaining_ms(room, 6000U) == 0U);
    assert(auction_room_expire(&state, room, 6000U));
    assert(room->ended && room->auction_status == AUCTION_ENDED);
    assert(room->has_bid && room->current_price == 100000);
    assert(strcmp(room->highest_bidder_id, "P001") == 0);
    assert(!auction_room_expire(&state, room, 6000U));
    assert(!auction_room_expire(&state, room, 7000U));
    assert(!auction_room_timer_start(room, 7000U, 1000U));
    assert(auction_place_bid(room, "P002", 110000, &minimum) ==
           AUCTION_BID_NOT_ACTIVE);
}

static void test_reset_and_reopen(void)
{
    struct auction_state state;
    struct auction_room *room;
    int64_t minimum;

    auction_state_init(&state);
    room = auction_room_find(&state, "R001");
    assert(room != NULL);
    assert(auction_room_timer_start(room, 1000U, 5000U));
    room->warning_30_sent = room->warning_10_sent = true;
    assert(auction_place_bid(room, "P001", 100000, &minimum) == AUCTION_BID_OK);
    assert(auction_room_timer_reset(room, 5999U, 5000U));
    assert(!room->warning_30_sent && !room->warning_10_sent);
    assert(auction_room_remaining_ms(room, 6000U) == 4999U);
    assert(!auction_room_expire(&state, room, 10998U));
    assert(!auction_room_timer_reset(room, 10999U, 5000U));
    assert(auction_room_expire(&state, room, 10999U));
    assert(room->has_bid && room->bid_count == 1U);
    assert(auction_room_reopen(room));
    assert(strcmp(room->auction_id, "A002") == 0);
    assert(room->auction_status == AUCTION_WAITING && !room->timer_active);
    assert(!room->ended && !room->has_bid && room->current_price == 0 && room->bid_count == 0U);
    assert(!auction_room_reopen(room));
    assert(auction_room_timer_start(room, 12000U, 5000U));
}

static void test_offline_reconnect_grace(void)
{
    struct auction_state state;
    struct auction_room *room;
    struct participant *alice, *bob, *carol, *reconnected;
    int64_t minimum;
    const uint64_t grace = 1000U;

    auction_state_init(&state);
    room = auction_room_find(&state, "R001");
    assert(room != NULL);
    assert(participant_connect(&state, "Alice", &alice) == STATE_OK);
    assert(participant_connect(&state, "Bob", &bob) == STATE_OK);
    assert(participant_connect(&state, "Carol", &carol) == STATE_OK);
    assert(auction_room_join(&state, alice, "R001") == STATE_OK);
    assert(auction_room_join(&state, bob, "R001") == STATE_OK);
    assert(auction_room_join(&state, carol, "R002") == STATE_OK);
    assert(auction_room_timer_start(room, 1000U, 1000U));
    assert(auction_place_bid(room, alice->id, 100000, &minimum) == AUCTION_BID_OK);
    assert(auction_room_expire(&state, room, 2000U));
    assert(strcmp(bob->saved_result.auction_id, "A001") == 0);
    participant_disconnect(alice);
    assert(!auction_room_release_offline_members(&state, room, 2100U, grace));
    assert(!room->reconnect_grace_active);

    participant_disconnect(bob);
    assert(!auction_room_release_offline_members(&state, room, 2200U, grace));
    assert(room->reconnect_grace_active);
    assert(participant_reconnect(&state, alice->id, alice->token, &reconnected) == STATE_OK);
    assert(strcmp(reconnected->current_room_id, "R001") == 0);
    assert(!auction_room_release_offline_members(&state, room, 3199U, grace));
    assert(!room->reconnect_grace_active);
    participant_disconnect(alice);
    assert(!auction_room_release_offline_members(&state, room, 3200U, grace));
    assert(!auction_room_release_offline_members(&state, room, 4199U, grace));
    assert(room->participant_count == 2U);
    assert(auction_room_release_offline_members(&state, room, 4200U, grace));
    assert(room->ended && room->participant_count == 0U);
    assert(strcmp(alice->current_room_id, NO_ROOM) == 0);
    assert(strcmp(bob->current_room_id, NO_ROOM) == 0);
    assert(strcmp(carol->current_room_id, "R002") == 0);
    assert(strcmp(alice->saved_result.room_id, "R001") == 0);
    assert(strcmp(bob->saved_result.auction_id, "A001") == 0);
    assert(strcmp(bob->saved_result.winner_id, alice->id) == 0);
    assert(bob->saved_result.price == 100000);
    assert(carol->saved_result.room_id[0] == '\0');
    assert(auction_room_reopen(room));
    assert(strcmp(room->auction_id, "A002") == 0);
    assert(strcmp(alice->saved_result.auction_id, "A001") == 0);
}

static void test_last_win_survives_a_new_result(void)
{
    struct auction_state state;
    struct auction_room *room;
    struct participant *winner;
    int64_t minimum;

    auction_state_init(&state);
    room = auction_room_find(&state, "R001");
    assert(room != NULL);
    assert(participant_connect(&state, "Winner", &winner) == STATE_OK);
    assert(auction_room_join(&state, winner, room->id) == STATE_OK);
    assert(auction_room_timer_start(room, 1000U, 1000U));
    assert(auction_place_bid(room, winner->id, 100000, &minimum) == AUCTION_BID_OK);
    participant_disconnect(winner);
    assert(auction_room_expire(&state, room, 2000U));
    assert(auction_room_reopen(room));
    assert(auction_room_timer_start(room, 3000U, 1000U));
    assert(auction_room_expire(&state, room, 4000U));
    assert(strcmp(winner->saved_result.auction_id, "A002") == 0);
    assert(winner->saved_result.winner_id[0] == '\0');
    assert(strcmp(winner->last_win.auction_id, "A001") == 0);
    assert(strcmp(winner->last_win.winner_id, winner->id) == 0);
    assert(winner->last_win.price == 100000);
}

static void test_independent_room_deadlines_and_no_bids(void)
{
    struct auction_state state;
    struct auction_room *first;
    struct auction_room *second;

    auction_state_init(&state);
    first = auction_room_find(&state, "R001");
    second = auction_room_find(&state, "R002");
    assert(first != NULL && second != NULL);
    assert(auction_room_timer_start(first, 100U, 1000U));
    assert(auction_room_timer_start(second, 100U, 3000U));
    assert(auction_room_expire(&state, first, 1100U));
    assert(first->ended && !first->has_bid);
    assert(!second->ended && second->auction_status == AUCTION_RUNNING);
    assert(auction_room_remaining_ms(second, 1100U) == 2000U);
    assert(!auction_room_expire(&state, second, 3099U));
    assert(auction_room_expire(&state, second, 3100U));
    assert(second->ended && !second->has_bid);
}

static void test_invalid_duration_and_overflow(void)
{
    struct auction_state state;
    struct auction_room *room;

    auction_state_init(&state);
    room = auction_room_find(&state, "R001");
    assert(room != NULL);
    assert(!auction_room_timer_start(NULL, 0U, 1000U));
    assert(auction_room_remaining_ms(NULL, 0U) == 0U);
    assert(!auction_room_expire(&state, NULL, UINT64_MAX));
    assert(!auction_room_timer_start(room, 0U, 0U));
    assert(!auction_room_timer_start(room, 0U, 999U));
    assert(!auction_room_timer_start(room, 0U, 3600001U));
    assert(!auction_room_timer_start(room, UINT64_MAX - 999U, 1000U));
    assert(!room->ended);
    assert(auction_room_timer_start(room, 0U, 3600000U));
    assert(!auction_room_timer_start(room, 10U, 1000U));
    assert(auction_room_remaining_ms(room, 10U) == 3599990U);
}

int main(void)
{
    test_deadline_and_one_time_expiry();
    test_reset_and_reopen();
    test_offline_reconnect_grace();
    test_last_win_survives_a_new_result();
    test_independent_room_deadlines_and_no_bids();
    test_invalid_duration_and_overflow();
    puts("auction timer tests passed");
    return 0;
}
