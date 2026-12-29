#include <gtest/gtest.h>
#include "helpers/RoutingPolicy.h"

using namespace mesh;

static Packet makeFlood(uint8_t route_type, uint8_t payload_type, uint8_t hops) {
    Packet p;
    p.header = route_type | (payload_type << PH_TYPE_SHIFT);
    p.setPathHashSizeAndCount(1, hops);
    p.payload_len = 1;
    if (route_type == ROUTE_TYPE_TRANSPORT_FLOOD) {
        p.transport_codes[0] = 1;  // has to be non-zero
    }
    return p;
}

TEST(FloodHopLimit, UnscopedFloodIsDroppedAtFirstHopWhenMaxUnscopedIsZero) {
    auto pkt = makeFlood(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_RESPONSE, 0);
    EXPECT_TRUE(isFloodHopLimitExceeded(&pkt, 64, 0, 8));
}

TEST(FloodHopLimit, ScopedFloodIsForwardedWhenMaxUnscopedIsZero) {
    for (uint8_t hops = 0; hops < 4; hops++) {
        auto pkt = makeFlood(ROUTE_TYPE_TRANSPORT_FLOOD, PAYLOAD_TYPE_RESPONSE, hops);
        EXPECT_FALSE(isFloodHopLimitExceeded(&pkt, 64, 0, 8)) << "hops=" << (int)hops;
    }
}

TEST(FloodHopLimit, UnscopedFloodSurvivesUpToMaxUnscopedHops) {
    // matches the reported workaround: raising flood.max.unscoped to the expected hop count
    auto ok = makeFlood(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_RESPONSE, 2);
    EXPECT_FALSE(isFloodHopLimitExceeded(&ok, 64, 3, 8));

    auto too_far = makeFlood(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_RESPONSE, 3);
    EXPECT_TRUE(isFloodHopLimitExceeded(&too_far, 64, 3, 8));
}

TEST(FloodHopLimit, ScopedFloodStillHonoursFloodMaxAndAdvertMax) {
    auto beyond_max = makeFlood(ROUTE_TYPE_TRANSPORT_FLOOD, PAYLOAD_TYPE_RESPONSE, 5);
    EXPECT_TRUE(isFloodHopLimitExceeded(&beyond_max, 5, 64, 8));

    auto advert = makeFlood(ROUTE_TYPE_TRANSPORT_FLOOD, PAYLOAD_TYPE_ADVERT, 8);
    EXPECT_TRUE(isFloodHopLimitExceeded(&advert, 64, 64, 8));
}

// flood.max.unscoped=0 hits adverts too, well before flood_max_advert applies: a node
// still advertising un-scoped is invisible past its immediate neighbours
TEST(FloodHopLimit, UnscopedAdvertIsAlsoDroppedAtHopZero) {
    auto advert = makeFlood(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_ADVERT, 0);
    EXPECT_TRUE(isFloodHopLimitExceeded(&advert, 64, 0, 8));

    auto scoped = makeFlood(ROUTE_TYPE_TRANSPORT_FLOOD, PAYLOAD_TYPE_ADVERT, 0);
    EXPECT_FALSE(isFloodHopLimitExceeded(&scoped, 64, 0, 8));
}

// At this use of the channel, how many repeaters may a flood of this kind have crossed?
static int reachOf(Packet pkt, float use, uint8_t busy = 60) {
    int n = 0;
    while (n < 63) {
        pkt.setPathHashCount(n + 1);
        if (isTooFarForLoad(&pkt, use, busy)) break;
        n++;
    }
    return n;
}

static Packet makeAdvert(uint8_t node_type) {
    auto p = makeFlood(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_ADVERT, 0);
    memset(p.payload, 0, sizeof(p.payload));
    p.payload[100] = 0x90 | node_type;
    p.payload_len = 110;
    return p;
}

TEST(AutomaticLimit, TheBusierTheShorter) {
    const float use[] = {0, 0.1f, 0.19f, 0.29f, 0.59f, 0.89f};
    const int group[] = {63, 18, 9, 6, 3, 2}, request[] = {63, 36, 18, 12, 6, 4}, message[] = {63, 54, 28, 18, 9, 6}, advert[] = {16, 4, 2, 1, 0, 0};
    for (int i = 0; i < 6; i++) {
        EXPECT_NEAR(group[i], reachOf(makeFlood(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_GRP_TXT, 0), use[i]), i == 1);
        EXPECT_EQ(request[i], reachOf(makeFlood(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_REQ, 0), use[i]));
        EXPECT_EQ(request[i], reachOf(makeFlood(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_ANON_REQ, 0), use[i]));
        for (uint8_t type : {PAYLOAD_TYPE_TXT_MSG, PAYLOAD_TYPE_ACK, PAYLOAD_TYPE_PATH, PAYLOAD_TYPE_RESPONSE}) {
            EXPECT_EQ(message[i], reachOf(makeFlood(ROUTE_TYPE_FLOOD, type, 0), use[i])) << "type=" << (int)type;
        }
        for (uint8_t node_type : {2, 3, 4}) EXPECT_EQ(advert[i], reachOf(makeAdvert(node_type), use[i]));      // repeater, room, sensor
        EXPECT_EQ(reachOf(makeFlood(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_GRP_TXT, 0), use[i]), reachOf(makeAdvert(1), use[i]));   // a person
    }
}

TEST(AutomaticLimit, WhoeverHearsTheSenderAlwaysPassesItOn) {
    auto pkt = makeAdvert(2);
    EXPECT_FALSE(isTooFarForLoad(&pkt, 1.0f, 10));
    pkt.setPathHashCount(1);
    EXPECT_TRUE(isTooFarForLoad(&pkt, 1.0f, 10));
}

TEST(AutomaticLimit, ZeroSwitchesItOff) {
    EXPECT_EQ(63, reachOf(makeFlood(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_GRP_TXT, 0), 1.0f, 0));
    EXPECT_EQ(63, reachOf(makeAdvert(2), 1.0f, 0));
}

TEST(AutomaticLimit, AGroupMessageCrossesAtLeastOneRepeater) {
    EXPECT_EQ(1, reachOf(makeFlood(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_GRP_TXT, 0), 1.0f, 10));
}

TEST(AutomaticLimit, SeesTheKindOfAVersion2Packet) {
    auto pkt = makeFlood(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_GRP_DATA, 0);
    uint8_t sealed[60] = {0};
    pkt.payload_len = mcv2::wrapCarrier(mcv2::MESSAGE, sealed, sizeof(sealed), pkt.payload);
    EXPECT_EQ(9, reachOf(pkt, 0.59f));
    pkt.payload_len = mcv2::wrapCarrier(mcv2::GROUP, sealed, sizeof(sealed), pkt.payload);
    EXPECT_EQ(3, reachOf(pkt, 0.59f));

    pkt.header = PAYLOAD_VER_2 << PH_VER_SHIFT | mcv2::MESSAGE << PH_TYPE_SHIFT | ROUTE_TYPE_FLOOD;
    memset(pkt.payload, 0, sizeof(pkt.payload));
    pkt.payload_len = 60;
    EXPECT_EQ(9, reachOf(pkt, 0.59f));
    pkt.header = PAYLOAD_VER_2 << PH_VER_SHIFT | mcv2::LOCAL << PH_TYPE_SHIFT | ROUTE_TYPE_FLOOD;     // counts its relays itself
    EXPECT_EQ(63, reachOf(pkt, 0.59f));
    pkt.header = PAYLOAD_VER_3 << PH_VER_SHIFT | ROUTE_TYPE_FLOOD;      // unknown, so it can wait
    EXPECT_EQ(3, reachOf(pkt, 0.59f));
}

TEST(ReplyRoute, FloodRequestGetsAPathReturn) {
    EXPECT_EQ(REPLY_ROUTE_PATH_RETURN,
              chooseReplyRoute(true, false, false));
    EXPECT_EQ(REPLY_ROUTE_PATH_RETURN,
              chooseReplyRoute(true, false, true));
}

TEST(ReplyRoute, DirectRequestWithSuppliedPathRepliesDirect) {
    EXPECT_EQ(REPLY_ROUTE_DIRECT_SUPPLIED, chooseReplyRoute(false, true, false));
}

// the reported bug: a DIRECT login (app already has a path) was answered by flooding, even
// with an out_path stored. Under flood.max.unscoped=0 that reply never arrives.
TEST(ReplyRoute, DirectRequestWithKnownOutPathRepliesDirect) {
    EXPECT_EQ(REPLY_ROUTE_DIRECT_OUT_PATH,
              chooseReplyRoute(false, false, true));
}

TEST(ReplyRoute, SuppliedPathWinsOverStoredOutPath) {
    EXPECT_EQ(REPLY_ROUTE_DIRECT_SUPPLIED, chooseReplyRoute(false, true, true));
}

TEST(ReplyRoute, DirectRequestWithNoReturnPathFallsBackToFlood) {
    EXPECT_EQ(REPLY_ROUTE_FLOOD, chooseReplyRoute(false, false, false));
}

TEST(ReplyScope, MirrorsTheRequestScopeWhenKnown) {
    EXPECT_EQ(REPLY_SCOPE_REQUEST, chooseReplyScope(true,
                                                    false,
                                                    false));
    EXPECT_EQ(REPLY_SCOPE_REQUEST, chooseReplyScope(true, false, true));
}

// un-scoped is itself a known scope, so mirror it. Replying scoped would change a path that
// works today, and repeaters not holding our default Region would drop it anyway.
TEST(ReplyScope, RepliesUnscopedToAnUnscopedFloodEvenWhenADefaultScopeExists) {
    EXPECT_EQ(REPLY_SCOPE_NONE, chooseReplyScope(false,
                                                 true,
                                                 true));
}

// second half of the bug: a DIRECT request carries no transport codes, so recv_pkt_region is
// always NULL. Un-scoped is dropped under flood.max.unscoped=0, and floods the mesh otherwise.
TEST(ReplyScope, FallsBackToDefaultScopeWhenRequestScopeUnknown) {
    EXPECT_EQ(REPLY_SCOPE_DEFAULT, chooseReplyScope(false,
                                                    false,
                                                    true));
}

TEST(ReplyScope, SendsUnscopedOnlyWhenNoScopeIsAvailableAtAll) {
    EXPECT_EQ(REPLY_SCOPE_NONE, chooseReplyScope(false, false, false));
    EXPECT_EQ(REPLY_SCOPE_NONE, chooseReplyScope(false, true, false));
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
