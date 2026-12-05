// AsyncTCP stub: a client with a settable send-buffer space that records what
// was written, and a close() that runs the disconnect callback synchronously
// (as AsyncTCP does). AsyncServer only exists so code that declares one builds.
#ifndef NATIVE_STUB_ASYNCTCP_H
#define NATIVE_STUB_ASYNCTCP_H

#include "Arduino.h"
#include <functional>
#include <string>

class AsyncClient;
typedef std::function<void(void*, AsyncClient*)> AcConnectHandler;
typedef std::function<void(void*, AsyncClient*, int8_t)> AcErrorHandler;

class AsyncClient {
public:
    bool isConnected = true;
    size_t freeSpace = 5744;   // lwIP send buffer room
    std::string written;
    int closeCalls = 0;
    int writeCalls = 0;

    bool connected() const { return isConnected; }
    size_t space() const { return isConnected ? freeSpace : 0; }
    size_t write(const char* data, size_t size, uint8_t apiflags = 0) {
        (void)apiflags;
        writeCalls++;
        size_t n = size <= freeSpace ? size : freeSpace;
        written.append(data, n);
        freeSpace -= n;
        return n;
    }
    void close() {
        closeCalls++;
        isConnected = false;
        if (disconnectCb) disconnectCb(disconnectArg, this);
    }
    void setNoDelay(bool) const {}
    void onDisconnect(AcConnectHandler cb, void* arg = 0) { disconnectCb = cb; disconnectArg = arg; }
    void onError(AcErrorHandler, void* = 0) {}

private:
    AcConnectHandler disconnectCb;
    void* disconnectArg = nullptr;
};

class AsyncServer {
public:
    explicit AsyncServer(uint16_t) {}
    void onClient(AcConnectHandler, void*) {}
    void begin() {}
    void end() {}
};

#endif // NATIVE_STUB_ASYNCTCP_H
