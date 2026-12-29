#pragma once

#include <memory>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

namespace sam::platform {

// The remote-control connection of a Chromium browser started with --remote-debugging-port.
// Blocking, for one thread at a time.
class DevTools {
public:
    // Null while no browser answers on the port, which includes one that is still starting.
    static std::unique_ptr<DevTools> connect(int port);
    ~DevTools();
    DevTools(const DevTools&) = delete;
    DevTools& operator=(const DevTools&) = delete;

    // The result of a command, or nothing when the browser refused it or is gone. `session` is
    // the id Target.attachToTarget gave, for the commands that belong to one tab.
    std::optional<nlohmann::json> call(const std::string& method, nlohmann::json params,
                                       const std::string& session = {});

private:
    DevTools() = default;
    void* http_ = nullptr;
    void* host_ = nullptr;
    void* socket_ = nullptr;
    int last_id_ = 0;
};

// A port of this computer that nothing uses, 0 if there is none.
int free_local_port();

}  // namespace sam::platform
