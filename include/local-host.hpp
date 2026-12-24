
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <ixwebsocket/IXWebSocketServer.h>

class LocalHostServer{
private:
    std::atomic<bool> Running{false};
    std::unique_ptr<ix::WebSocketServer> Server;
public:
    std::function<void(const std::string&)> OnLog;
    bool Start();
    void Wait();
    void Stop();
    bool IsRunning() const;
    bool Send(const std::string& Message);
};