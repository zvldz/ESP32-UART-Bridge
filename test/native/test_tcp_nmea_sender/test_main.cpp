// Native tests: TcpNmeaSender - client list, limit and eviction, whole
// sentences only (a client without room skips a sentence, never gets part of
// it), nothing queued without clients, closeAll() when WiFi goes down
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <cstring>
#include <string>
#include <vector>
#include "protocols/packet_memory_pool.h"
#include "protocols/tcp_nmea_sender.h"

Config config;
DeviceStatistics g_deviceStats;

static TcpNmeaSender* sender = nullptr;
static std::vector<AsyncClient*> owned;

// Client whose disconnect callback mirrors main.cpp: unregister, then the
// caller would delete it (kept alive here so the test can inspect it)
static AsyncClient* newClient(size_t space = 5744) {
    AsyncClient* c = new AsyncClient();
    c->freeSpace = space;
    c->onDisconnect([](void*, AsyncClient* cl) { sender->removeClient(cl); });
    owned.push_back(c);
    return c;
}

static ParsedPacket sentencePacket(const char* s) {
    size_t len = strlen(s);
    size_t allocSize = 0;
    ParsedPacket p;
    p.data = PacketMemoryPool::getInstance()->allocate(len, allocSize);
    memcpy(p.data, s, len);
    p.size = len;
    p.allocSize = allocSize;
    p.pool = PacketMemoryPool::getInstance();
    return p;
}

// Queue one sentence (the queue takes its own copy, like the pipeline)
static bool queueSentence(const char* s) {
    ParsedPacket p = sentencePacket(s);
    bool ok = sender->enqueue(p);
    p.free();
    return ok;
}

static const char* GGA = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n";
static const char* RMC = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n";

void setUp() {
    test_set_millis(1000);
    g_deviceStats.device4.txBytes.store(0);
    g_deviceStats.device4.txPackets.store(0);
    sender = new TcpNmeaSender();
}

void tearDown() {
    delete sender;
    sender = nullptr;
    for (AsyncClient* c : owned) delete c;
    owned.clear();
}

void test_nothing_queued_without_clients() {
    TEST_ASSERT_FALSE(sender->isReady());
    TEST_ASSERT_FALSE(queueSentence(GGA));
    TEST_ASSERT_EQUAL(0, sender->getQueueDepth());
}

void test_sentence_reaches_client_whole() {
    AsyncClient* c = newClient();
    sender->addClient(c);
    TEST_ASSERT_TRUE(sender->isReady());
    TEST_ASSERT_TRUE(queueSentence(GGA));
    TEST_ASSERT_TRUE(queueSentence(RMC));
    sender->processSendQueue();
    TEST_ASSERT_EQUAL_STRING((std::string(GGA) + RMC).c_str(), c->written.c_str());
    TEST_ASSERT_EQUAL(0, sender->getQueueDepth());
    TEST_ASSERT_EQUAL(strlen(GGA) + strlen(RMC), g_deviceStats.device4.txBytes.load());
    TEST_ASSERT_EQUAL(2, g_deviceStats.device4.txPackets.load());
}

void test_every_client_gets_the_sentence() {
    AsyncClient* a = newClient();
    AsyncClient* b = newClient();
    sender->addClient(a);
    sender->addClient(b);
    queueSentence(GGA);
    sender->processSendQueue();
    TEST_ASSERT_EQUAL_STRING(GGA, a->written.c_str());
    TEST_ASSERT_EQUAL_STRING(GGA, b->written.c_str());
    // Counted once per sentence, not once per client
    TEST_ASSERT_EQUAL(strlen(GGA), g_deviceStats.device4.txBytes.load());
}

void test_slow_client_skips_whole_sentence() {
    AsyncClient* slow = newClient(10);   // less room than one sentence
    AsyncClient* fast = newClient();
    sender->addClient(slow);
    sender->addClient(fast);
    queueSentence(GGA);
    sender->processSendQueue();
    TEST_ASSERT_EQUAL(0, slow->written.size());  // nothing torn
    TEST_ASSERT_EQUAL_STRING(GGA, fast->written.c_str());
    TEST_ASSERT_EQUAL(1, sender->getClientSkips());
}

void test_no_room_anywhere_waits_in_queue() {
    AsyncClient* slow = newClient(10);
    sender->addClient(slow);
    queueSentence(GGA);
    sender->processSendQueue();
    TEST_ASSERT_EQUAL(0, slow->written.size());
    TEST_ASSERT_EQUAL(0, sender->getDroppedCount());
    TEST_ASSERT_EQUAL(0, sender->getClientSkips());
    TEST_ASSERT_EQUAL(0, g_deviceStats.device4.txBytes.load());
    TEST_ASSERT_EQUAL(1, sender->getQueueDepth());
    // Send buffer drained (ACKs arrived): the waiting sentence goes out
    slow->freeSpace = 5744;
    sender->processSendQueue();
    TEST_ASSERT_EQUAL_STRING(GGA, slow->written.c_str());
    TEST_ASSERT_EQUAL(0, sender->getQueueDepth());
}

void test_full_queue_drops_oldest_while_stalled() {
    AsyncClient* c = newClient(0);
    sender->addClient(c);
    queueSentence(GGA);                 // oldest: dropped when the queue overflows
    for (size_t i = 0; i < TcpNmeaSender::QUEUE_PACKETS; i++) queueSentence(RMC);
    sender->processSendQueue();
    TEST_ASSERT_EQUAL(TcpNmeaSender::QUEUE_PACKETS, sender->getQueueDepth());
    TEST_ASSERT_EQUAL(1, sender->getDroppedCount());
    c->freeSpace = 100000;
    sender->processSendQueue();
    TEST_ASSERT_EQUAL(0, sender->getQueueDepth());
    TEST_ASSERT_EQUAL(TcpNmeaSender::QUEUE_PACKETS * strlen(RMC), c->written.size());
    TEST_ASSERT_EQUAL(0, c->written.compare(0, strlen(RMC), RMC));
}

void test_disconnected_client_skipped() {
    AsyncClient* gone = newClient();
    AsyncClient* live = newClient();
    sender->addClient(gone);
    sender->addClient(live);
    gone->isConnected = false;        // disconnect callback not run yet
    queueSentence(GGA);
    sender->processSendQueue();
    TEST_ASSERT_EQUAL(0, gone->written.size());
    TEST_ASSERT_EQUAL_STRING(GGA, live->written.c_str());
}

void test_limit_closes_oldest_client() {
    std::vector<AsyncClient*> cs;
    for (size_t i = 0; i < TcpNmeaSender::MAX_CLIENTS; i++) {
        cs.push_back(newClient());
        sender->addClient(cs.back());
    }
    AsyncClient* extra = newClient();
    sender->addClient(extra);
    TEST_ASSERT_EQUAL(1, cs[0]->closeCalls);      // oldest closed
    TEST_ASSERT_EQUAL(TcpNmeaSender::MAX_CLIENTS, sender->getClientCount());
    queueSentence(GGA);
    sender->processSendQueue();
    TEST_ASSERT_EQUAL(0, cs[0]->written.size());
    TEST_ASSERT_EQUAL_STRING(GGA, extra->written.c_str());
}

void test_last_client_gone_releases_queue() {
    AsyncClient* c = newClient();
    sender->addClient(c);
    queueSentence(GGA);
    queueSentence(RMC);
    TEST_ASSERT_EQUAL(2, sender->getQueueDepth());
    c->close();                        // disconnect callback removes it
    TEST_ASSERT_FALSE(sender->isReady());
    sender->processSendQueue();
    TEST_ASSERT_EQUAL(0, sender->getQueueDepth());
    TEST_ASSERT_EQUAL(0, c->written.size());
}

void test_close_all_for_wifi_stop() {
    AsyncClient* a = newClient();
    AsyncClient* b = newClient();
    sender->addClient(a);
    sender->addClient(b);
    sender->closeAll();
    TEST_ASSERT_EQUAL(1, a->closeCalls);
    TEST_ASSERT_EQUAL(1, b->closeCalls);
    TEST_ASSERT_EQUAL(0, sender->getClientCount());
    TEST_ASSERT_FALSE(sender->isReady());
    TEST_ASSERT_FALSE(queueSentence(GGA));
}

void test_send_direct_whole_sentence() {
    AsyncClient* c = newClient();
    sender->addClient(c);
    size_t n = sender->sendDirect(reinterpret_cast<const uint8_t*>(GGA), strlen(GGA));
    TEST_ASSERT_EQUAL(strlen(GGA), n);
    TEST_ASSERT_EQUAL_STRING(GGA, c->written.c_str());
}

void test_queued_sentences_joined_into_one_write() {
    AsyncClient* c = newClient();
    sender->addClient(c);
    queueSentence(GGA);
    queueSentence(RMC);
    sender->processSendQueue();
    TEST_ASSERT_EQUAL(1, c->writeCalls);
    TEST_ASSERT_EQUAL_STRING((std::string(GGA) + RMC).c_str(), c->written.c_str());
    TEST_ASSERT_EQUAL(2, sender->getSentCount());
    TEST_ASSERT_EQUAL(2, g_deviceStats.device4.txPackets.load());
}

void test_partial_room_gets_whole_sentences_only() {
    AsyncClient* c = newClient(strlen(GGA) + 5);  // room for GGA, not GGA + RMC
    sender->addClient(c);
    queueSentence(GGA);
    queueSentence(RMC);
    sender->processSendQueue();
    TEST_ASSERT_EQUAL_STRING(GGA, c->written.c_str());
    TEST_ASSERT_EQUAL(1, sender->getSentCount());
    TEST_ASSERT_EQUAL(0, sender->getDroppedCount());
    TEST_ASSERT_EQUAL(1, sender->getQueueDepth());  // RMC waits for room
    TEST_ASSERT_EQUAL(0, sender->getClientSkips());
    c->freeSpace = 5744;
    sender->processSendQueue();
    TEST_ASSERT_EQUAL_STRING((std::string(GGA) + RMC).c_str(), c->written.c_str());
}

void test_slow_client_skips_what_fast_client_got() {
    AsyncClient* slow = newClient(strlen(GGA) + 5);  // room for GGA only
    AsyncClient* fast = newClient();
    sender->addClient(slow);
    sender->addClient(fast);
    queueSentence(GGA);
    queueSentence(RMC);
    sender->processSendQueue();
    TEST_ASSERT_EQUAL_STRING(GGA, slow->written.c_str());
    TEST_ASSERT_EQUAL_STRING((std::string(GGA) + RMC).c_str(), fast->written.c_str());
    TEST_ASSERT_EQUAL(1, sender->getClientSkips());  // RMC, for the slow client
    TEST_ASSERT_EQUAL(0, sender->getQueueDepth());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_nothing_queued_without_clients);
    RUN_TEST(test_sentence_reaches_client_whole);
    RUN_TEST(test_every_client_gets_the_sentence);
    RUN_TEST(test_slow_client_skips_whole_sentence);
    RUN_TEST(test_no_room_anywhere_waits_in_queue);
    RUN_TEST(test_full_queue_drops_oldest_while_stalled);
    RUN_TEST(test_disconnected_client_skipped);
    RUN_TEST(test_limit_closes_oldest_client);
    RUN_TEST(test_last_client_gone_releases_queue);
    RUN_TEST(test_close_all_for_wifi_stop);
    RUN_TEST(test_send_direct_whole_sentence);
    RUN_TEST(test_queued_sentences_joined_into_one_write);
    RUN_TEST(test_partial_room_gets_whole_sentences_only);
    RUN_TEST(test_slow_client_skips_what_fast_client_got);
    return UNITY_END();
}
