#include "nats_client.h"

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

// a server that takes the TCP connection and then says nothing, so a connect
// attempt stays pending until its timeout
static int SilentServer(int& port) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    if (fd < 0 || bind(fd, reinterpret_cast<sockaddr*>(&addr), len) != 0 || listen(fd, 8) != 0 ||
        getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        return -1;
    }
    port = ntohs(addr.sin_port);
    return fd;
}

// Disconnect and a second Connect must not wait for the pending attempt
static int PendingConnectDoesNotBlock() {
    using Clock = std::chrono::steady_clock;
    int port = 0;
    const int server = SilentServer(port);
    if (server < 0) return 10;
    const std::string url = "nats://127.0.0.1:" + std::to_string(port);

    int result = 0;
    {
        NatsClient client;
        client.Connect(url);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        const auto start = Clock::now();
        client.Connect(url);
        client.Disconnect();
        const auto spent = Clock::now() - start;
        if (spent > std::chrono::milliseconds(500)) {
            std::fprintf(stderr, "blocked for %lld ms\n",
                         static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(spent).count()));
            result = 11;
        }
        if (client.GetConnectionStatus() != "Disconnected") result = 12;
        // the abandoned attempts must not report back once they give up
    }
    close(server);
    return result;
}
#endif

int main() {
    NatsClient client;

    if (client.IsConnected()) {
        return 1;
    }

    if (client.Connect("")) {
        return 2;
    }

    // Start a connect attempt and immediately tear it down to exercise lifecycle safety.
    if (!client.Connect("nats://127.0.0.1:1")) {
        return 3;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    client.Disconnect();
    client.Disconnect(); // Idempotency smoke check.

    if (client.IsConnected()) {
        return 4;
    }

#ifndef _WIN32
    return PendingConnectDoesNotBlock();
#else
    return 0;
#endif
}
