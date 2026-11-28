#ifndef TCP_NMEA_SENDER_H
#define TCP_NMEA_SENDER_H

#include "packet_sender.h"
#include "../logging.h"
#include "../types.h"
#include "spsc_ring.h"
#include <AsyncTCP.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <vector>

// NMEA TCP sender: broadcasts validated NMEA sentences (received via the
// protocol pipeline) to every connected TCP client. Clients register through
// the NMEA TCP server (main.cpp) via addClient/removeClient.
//
// Buffering: a single shared lock-free single-producer/single-consumer ring
// (SpscRing) sits between the UART parser (producer, runs in the UART task via
// sendDirect) and the TCP clients (consumer, runs in the sender task via
// processSendQueue). This absorbs bursts when a TCP client is slow without
// allocating a buffer per client, and uses no interrupt-disabling critical
// sections. Sentences are stored whole — a sentence that does not fully fit is
// rejected (never partially written), so TCP clients always receive complete,
// newline-terminated sentences in order.
//
// Threading: the client list is touched from two tasks — async_tcp
// (addClient/removeClient from the server callbacks, followed by `delete c`
// in onDisconnect) and the sender task (processSendQueue). Every access goes
// through clientsMutex, and the sender holds it for the whole send loop, so
// a client can't be removed (and then deleted by onDisconnect) while we are
// writing to it, and the vector is never reallocated under an iterator.
class TcpNmeaSender : public PacketSender {
private:
    // Connected clients (owned by the AsyncServer callbacks in main.cpp)
    std::vector<AsyncClient*> clients;
    SemaphoreHandle_t clientsMutex = nullptr;  // Guards `clients` (see class comment)

    static constexpr size_t MAX_CLIENTS = 8;      // Bounded to protect memory
    static constexpr size_t TX_BUFFER_SIZE = 8192; // ~170ms of burst at 480000 baud

    // Shared producer→consumer buffer (thread-safe). PSRAM-preferred to save
    // internal RAM on boards with PSRAM (falls back to internal RAM otherwise).
    SpscRing txBuffer;
    bool txBufferReady = false;
    uint32_t bufferOverflows = 0;  // Sentences dropped because the buffer was full

    void lockClients() {
        if (clientsMutex) xSemaphoreTake(clientsMutex, portMAX_DELAY);
    }
    void unlockClients() {
        if (clientsMutex) xSemaphoreGive(clientsMutex);
    }

    void sendToClient(AsyncClient* client, const uint8_t* data, size_t size) {
        if (!client || !client->connected()) return;
        client->write((const char*)data, size);
    }

    // Update counters once per sentence (not once per client) to avoid
    // redundant atomic operations when multiple clients are connected.
    void countSent(size_t bytes) {
        g_deviceStats.device4.txBytes.fetch_add(bytes, std::memory_order_relaxed);
        g_deviceStats.device4.txPackets.fetch_add(1, std::memory_order_relaxed);
        g_deviceStats.lastGlobalActivity.store(millis(), std::memory_order_relaxed);
    }

public:
    TcpNmeaSender() : PacketSender(DEFAULT_MAX_PACKETS, DEFAULT_MAX_BYTES) {
        clientsMutex = xSemaphoreCreateMutex();
        txBuffer.init(TX_BUFFER_SIZE);
        txBufferReady = true;
        log_msg(LOG_INFO, "TcpNmeaSender created (shared SPSC buffer %zu bytes)", TX_BUFFER_SIZE);
    }

    ~TcpNmeaSender() override {
        lockClients();
        clients.clear();
        unlockClients();
        if (clientsMutex) {
            vSemaphoreDelete(clientsMutex);
            clientsMutex = nullptr;
        }
    }

    // Register a newly connected client (called from server onClient callback)
    void addClient(AsyncClient* client) {
        if (!client) return;
        AsyncClient* evicted = nullptr;
        size_t count;
        lockClients();
        if (clients.size() >= MAX_CLIENTS) {
            evicted = clients.front();
            clients.erase(clients.begin());
        }
        clients.push_back(client);
        count = clients.size();
        unlockClients();

        // Close outside the lock: close() fires onDisconnect synchronously,
        // which calls removeClient() (takes the lock) and deletes the client.
        if (evicted) {
            evicted->close();
        }
        log_msg(LOG_INFO, "NMEA TCP client connected: %d connected", (int)count);
    }

    // Remove a client (called from server disconnect/error callbacks).
    // Once this returns, the sender task no longer references the client,
    // so the caller may delete it.
    void removeClient(AsyncClient* client) {
        lockClients();
        for (size_t i = 0; i < clients.size(); i++) {
            if (clients[i] == client) {
                clients.erase(clients.begin() + i);
                break;
            }
        }
        unlockClients();
    }

    size_t getClientCount() {
        lockClients();
        size_t n = clients.size();
        unlockClients();
        return n;
    }

    // Producer path (UART task): store a complete sentence into the shared
    // buffer. SpscRing::write is whole-or-nothing, so sentence boundaries are
    // preserved — a sentence that does not fully fit is dropped whole.
    size_t sendDirect(const uint8_t* data, size_t size) override {
        if (size == 0 || !txBufferReady) return 0;
        if (txBuffer.write(data, size)) {
            countSent(size);
            return size;
        }
        bufferOverflows++;
        return 0;
    }

    // Consumer path (sender task, ~250Hz): drain the shared buffer to all
    // connected clients.
    void processSendQueue(bool bulkMode = false) override {
        // Hold the lock for the whole pass: removeClient() (and the delete in
        // onDisconnect that follows it) waits until we are done with the clients.
        lockClients();

        // Not-connected clients are skipped by sendToClient(); they are removed
        // (and freed) by the onDisconnect callback, never here.

        if (!clients.empty() && txBufferReady) {
            // Forward whatever bytes are buffered. TCP preserves byte order, so
            // chunking across sentence boundaries is safe for the client.
            while (txBuffer.available() > 0) {
                SpscRing::Segment s1, s2;
                txBuffer.getSegments(s1, s2);
                size_t chunk = s1.size + s2.size;
                if (chunk == 0) break;
                for (AsyncClient* client : clients) {
                    if (s1.size > 0) sendToClient(client, s1.data, s1.size);
                    if (s2.size > 0) sendToClient(client, s2.data, s2.size);
                }
                txBuffer.commit(chunk);
                totalSent++;
            }
        }

        // Drain any queue-based packets (fallback path if enqueue is ever used)
        while (!packetQueue.empty()) {
            QueuedPacket* item = &packetQueue.front();
            for (AsyncClient* client : clients) {
                sendToClient(client, item->packet.data, item->packet.size);
            }
            if (!clients.empty()) {
                totalSent++;
                countSent(item->packet.size);
            }
            currentQueueBytes -= item->packet.size;
            item->packet.free();
            packetQueue.pop_front();
        }

        unlockClients();
    }

    bool isReady() const override {
        return true;  // Accept data even with no clients; buffered until drained
    }

    const char* getName() const override {
        return "NMEA-TCP";
    }

    // Diagnostics: sentences dropped because the shared buffer was full
    // (e.g. a slow client that couldn't drain fast enough).
    uint32_t getBufferOverflows() {
        return bufferOverflows;
    }
};

#endif // TCP_NMEA_SENDER_H
