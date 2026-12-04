#ifndef TCP_NMEA_SENDER_H
#define TCP_NMEA_SENDER_H

#include "packet_sender.h"
#include "../device_stats.h"
#include "../logging.h"
#include "../types.h"
#include <AsyncTCP.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

// NMEA TCP sender (Device 4 role NMEA TCP Server): every NMEA sentence the
// pipeline queues is written whole to every connected TCP client.
//
// Clients come from the server callbacks in main.cpp (async_tcp task):
// addClient() on connect, removeClient() on disconnect / error, after which
// the callback deletes the client. The sender task writes to the clients in
// processSendQueue(). clientsMutex guards the client list and is held for the
// whole write pass, so a client is never removed (and deleted) while a write
// to it is in progress.
//
// A sentence goes to a client only if the client's send buffer has room for
// all of it - a slow client misses whole sentences, never gets a torn one.
// Nothing is queued while no client is connected (no stale fixes on connect).
// Data from the clients is not read: the server only streams.
class TcpNmeaSender : public PacketSender {
public:
#if defined(BOARD_MINIKIT_ESP32)
    // lwIP allows 4 active TCP connections on MiniKit; the web UI needs the rest
    static constexpr size_t MAX_CLIENTS = 2;
#else
    static constexpr size_t MAX_CLIENTS = 8;
#endif
    static constexpr size_t QUEUE_PACKETS = 32;
    static constexpr size_t QUEUE_BYTES = 4096;
    static constexpr size_t MAX_SENTENCE = 512;

private:
    AsyncClient* clients[MAX_CLIENTS];
    size_t clientCount;
    std::atomic<size_t> connectedCount;  // Lock-free copy of clientCount for isReady()
    SemaphoreHandle_t clientsMutex;
    uint32_t clientSkips;  // Sentence copies skipped: a client had no room for it

    bool lockClients(TickType_t timeout) {
        return clientsMutex && xSemaphoreTake(clientsMutex, timeout) == pdTRUE;
    }
    void unlockClients() { xSemaphoreGive(clientsMutex); }

    // Write one whole sentence to every client with room for it. Caller holds
    // clientsMutex. Returns true if at least one client got it
    bool writeToClients(const uint8_t* data, size_t size) {
        bool delivered = false;
        for (size_t i = 0; i < clientCount; i++) {
            AsyncClient* c = clients[i];
            if (!c->connected()) continue;  // Removed by its disconnect callback
            if (c->space() < size) {
                clientSkips++;
                continue;
            }
            if (c->write(reinterpret_cast<const char*>(data), size) == size) {
                delivered = true;
            } else {
                clientSkips++;
            }
        }
        return delivered;
    }

    void countSent(size_t bytes) {
        g_deviceStats.device4.txBytes.fetch_add(bytes, std::memory_order_relaxed);
        g_deviceStats.device4.txPackets.fetch_add(1, std::memory_order_relaxed);
        g_deviceStats.lastGlobalActivity.store(millis(), std::memory_order_relaxed);
    }

public:
    TcpNmeaSender() :
        PacketSender(QUEUE_PACKETS, QUEUE_BYTES),
        clients{},
        clientCount(0),
        connectedCount(0),
        clientSkips(0) {
        clientsMutex = xSemaphoreCreateMutex();
        log_msg(LOG_INFO, "TcpNmeaSender created (max %u clients)", (unsigned)MAX_CLIENTS);
    }

    ~TcpNmeaSender() override {
        if (clientsMutex) vSemaphoreDelete(clientsMutex);
    }

    // New connection (server onClient callback). At the limit the oldest
    // client is closed to make room
    void addClient(AsyncClient* client) {
        if (!client || !lockClients(portMAX_DELAY)) return;
        AsyncClient* evicted = nullptr;
        if (clientCount >= MAX_CLIENTS) {
            evicted = clients[0];
            for (size_t i = 1; i < clientCount; i++) clients[i - 1] = clients[i];
            clientCount--;
        }
        clients[clientCount++] = client;
        connectedCount.store(clientCount, std::memory_order_relaxed);
        size_t count = clientCount;
        unlockClients();

        // Outside the lock: close() runs the disconnect callback, which calls
        // removeClient() and deletes the client
        if (evicted) {
            log_msg(LOG_INFO, "NMEA TCP: client limit %u reached, closing the oldest", (unsigned)MAX_CLIENTS);
            evicted->close();
        }
        log_msg(LOG_INFO, "NMEA TCP client connected: %u connected", (unsigned)count);
    }

    // Connection gone (disconnect / error callback). After it returns the
    // sender no longer touches the client, so the caller may delete it
    void removeClient(AsyncClient* client) {
        if (!lockClients(portMAX_DELAY)) return;
        bool found = false;
        for (size_t i = 0; i < clientCount; i++) {
            if (clients[i] == client) {
                for (size_t j = i + 1; j < clientCount; j++) clients[j - 1] = clients[j];
                clientCount--;
                found = true;
                break;
            }
        }
        connectedCount.store(clientCount, std::memory_order_relaxed);
        size_t count = clientCount;
        unlockClients();
        if (found) {
            log_msg(LOG_INFO, "NMEA TCP client disconnected: %u connected", (unsigned)count);
        }
    }

    // WiFi is going down: drop every client from the list first, then close
    // them (each close() runs its disconnect callback, which deletes it)
    void closeAll() {
        AsyncClient* toClose[MAX_CLIENTS];
        size_t n = 0;
        if (!lockClients(portMAX_DELAY)) return;
        for (size_t i = 0; i < clientCount; i++) toClose[n++] = clients[i];
        clientCount = 0;
        connectedCount.store(0, std::memory_order_relaxed);
        unlockClients();
        for (size_t i = 0; i < n; i++) toClose[i]->close();
    }

    size_t getClientCount() const { return connectedCount.load(std::memory_order_relaxed); }
    uint32_t getClientSkips() const { return clientSkips; }

    // Direct path (no queue): write one whole sentence to the clients now
    size_t sendDirect(const uint8_t* data, size_t size) override {
        if (!data || size == 0 || size > MAX_SENTENCE || !isReady()) return 0;
        if (!lockClients(pdMS_TO_TICKS(5))) return 0;
        bool delivered = writeToClients(data, size);
        unlockClients();
        if (!delivered) return 0;
        countSent(size);
        return size;
    }

    void processSendQueue(bool bulkMode = false) override {
        (void)bulkMode;
        QueueLock queue(queueMutex, pdMS_TO_TICKS(5));
        if (!queue.locked()) return;

        if (!isReady()) {
            // Last client gone: release whatever was queued for it
            while (dropOldestPacket()) {}
            return;
        }
        if (packetQueue.empty()) return;
        if (!lockClients(pdMS_TO_TICKS(5))) return;

        while (!packetQueue.empty()) {
            ParsedPacket& pkt = packetQueue.front().packet;
            if (writeToClients(pkt.data, pkt.size)) {
                countSent(pkt.size);
                totalSent++;
            } else {
                totalDropped++;  // No client had room for it
            }
            currentQueueBytes -= pkt.size;
            pkt.free();
            packetQueue.pop_front();
        }

        unlockClients();
    }

    bool isReady() const override {
        return connectedCount.load(std::memory_order_relaxed) > 0;
    }

    const char* getName() const override {
        return "NMEA-TCP";
    }

    bool enqueue(const ParsedPacket& packet) override {
        if (!packet.data || packet.size == 0 || packet.size > MAX_SENTENCE) {
            return false;
        }
        // No client - nothing would read it; do not hold memory for it
        if (!isReady()) {
            return false;
        }
        return PacketSender::enqueue(packet);
    }
};

#endif // TCP_NMEA_SENDER_H
