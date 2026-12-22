#include "RemoteControlServer.h"
#include <cydaw/base/EventLoop.h>
#include <cydaw/base/Process.h>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
using namespace cydaw;
void require(bool value, const char *text) {
  if (!value)
    throw std::runtime_error(text);
}
void setVariable(const char *name, const char *value) {
#if defined(_WIN32)
  // An empty value stays defined here, unlike with _putenv_s.
  SetEnvironmentVariableA(name, value);
#else
  value ? ::setenv(name, value, 1) : ::unsetenv(name);
#endif
}
int freePort() {
  base::StreamingSocket reserve;
  require(reserve.createListener(0, "127.0.0.1"), "a free port");
  return reserve.getBoundPort();
}
// One connection's bytes, what came back until the server closed it or nothing
// more came for a while. The caller's thread is the message thread.
struct Exchange {
  std::string answer;
  bool closed = false;
};
Exchange exchange(int port, const std::string &sent, int patienceMs) {
  auto work = std::async(std::launch::async, [&] {
    Exchange result;
    base::StreamingSocket socket;
    require(socket.connect("127.0.0.1", port, 1000), "client connects");
    if (!sent.empty())
      (void)socket.write(sent.data(), int(sent.size()));
    std::vector<char> bytes(65536);
    while (socket.waitUntilReady(true, patienceMs) > 0) {
      const int count = socket.read(bytes.data(), int(bytes.size()), false);
      if (count <= 0) {
        result.closed = true;
        break;
      }
      result.answer.append(bytes.data(), std::size_t(count));
      if (result.answer.back() == '\n')
        break;
    }
    return result;
  });
  while (work.wait_for(std::chrono::milliseconds(0)) !=
         std::future_status::ready) {
    base::EventLoop::dispatchPending();
    base::Thread::sleep(1);
  }
  return work.get();
}
// The session's token: made, kept private, asked for, forgotten at the end.
void sessionTokens() {
  using Server = app::RemoteControlServer;
  const auto handler = [](const base::Value &) {
    auto result = base::Object::Ptr(new base::Object());
    result->setProperty("ok", true);
    return base::Value(result.get());
  };
  setVariable("CYDAW_CONTROL_TOKEN", "given");
  require(Server::sessionAccess(1, true).token == "given" &&
              Server::sessionAccess(1, false).file == base::File{},
          "CYDAW_CONTROL_TOKEN is the token when it is set");
  setVariable("CYDAW_CONTROL_TOKEN", "");
  require(Server::sessionAccess(1, false).token.isEmpty(),
          "an empty CYDAW_CONTROL_TOKEN asks for an open port");
  setVariable("CYDAW_CONTROL_TOKEN", nullptr);
  require(Server::sessionAccess(1, true).token.isEmpty(),
          "an automated session's port is open");
  const auto port = freePort();
  const auto access = Server::sessionAccess(port, false);
  const auto other = Server::sessionAccess(port, false);
  require(access.token.length() == 64 && access.token != other.token &&
              access.file == Server::tokenFile(port),
          "each session has a token of its own");
  {
    Server server(port, handler, access);
    require(server.isListening() &&
                access.file.loadFileAsString().trim() == access.token,
            "the token is where the user's programs look for it");
#if !defined(_WIN32)
    require((std::filesystem::status(access.file.path()).permissions() &
             std::filesystem::perms(077)) == std::filesystem::perms::none,
            "the token file is the user's own");
#endif
    // Another CyDAW on the same port leaves the first one's token alone.
    Server second(port, handler, other);
    require(!second.isListening() &&
                access.file.loadFileAsString().trim() == access.token,
            "a taken port keeps its token");
    require(exchange(port, "{\"cmd\":\"ping\"}\n", 3000)
                    .answer.find("control-") != std::string::npos,
            "a request without the token is told where it is");
    require(exchange(port,
                     "{\"token\":\"" + access.token.toStdString() + "\"}\n",
                     3000)
                    .answer.find("true") != std::string::npos,
            "a request with the session's token is answered");
  }
  require(!access.file.exists(), "the token goes with its session");
}
void limits() {
  using Server = app::RemoteControlServer;
  std::atomic<int> calls{};
  const auto port = freePort();
  Server::Limits tight;
  tight.lineBytes = 1024 * 1024;
  tight.firstRequestMs = 700;
  tight.clients = 3;
  Server server(
      port,
      [&](const base::Value &) {
        ++calls;
        auto result = base::Object::Ptr(new base::Object());
        result->setProperty("ok", true);
        return base::Value(result.get());
      },
      Server::Access{}, tight);
  // Silent clients do not keep the next one waiting.
  base::StreamingSocket silent, slow;
  require(silent.connect("127.0.0.1", port, 1000) &&
              slow.connect("127.0.0.1", port, 1000),
          "silent clients connect");
  const auto start = std::chrono::steady_clock::now();
  require(exchange(port, "{}\n", 3000).answer.find("true") !=
                  std::string::npos &&
              std::chrono::steady_clock::now() - start <
                  std::chrono::milliseconds(600),
          "a client is served while others stay silent");
  // A fourth one is turned away, told why.
  base::StreamingSocket third;
  require(third.connect("127.0.0.1", port, 1000), "third client connects");
  base::Thread::sleep(100);
  require(exchange(port, "{}\n", 3000).answer.find("too many") !=
              std::string::npos,
          "too many clients is said");
  // Then let go of, all of them.
  char byte;
  require(silent.waitUntilReady(true, 3000) > 0 &&
              silent.read(&byte, 1, false) <= 0,
          "a client that says nothing is let go of");
  base::Thread::sleep(300);
  const auto endless =
      exchange(port, "{\"text\":\"" + std::string(3 * 1024 * 1024, 'a'), 3000);
  require(endless.answer.find("longer than 1 MiB") != std::string::npos,
          "an endless request is refused, told why");
  require(exchange(port, "GET / HTTP/1.1\r\n", 3000).answer.empty(),
          "a web request is refused at its first byte");
  require(calls == 1, "nothing refused reached the handler");
}
int main() {
  try {
    sessionTokens();
    limits();
    base::StreamingSocket reserve;
    require(reserve.createListener(0, "127.0.0.1"), "native loopback listener");
    const auto port = reserve.getBoundPort();
    require(port > 0, "native ephemeral port");
    reserve.close();
    int calls = 0;
    const auto uiThread = std::this_thread::get_id();
    app::RemoteControlServer server(
        port,
        [&](const base::Value &request) {
          require(std::this_thread::get_id() == uiThread,
                  "remote handler executes on UI owner");
          ++calls;
          auto result = base::Object::Ptr(new base::Object());
          result->setProperty("ok", true);
          result->setProperty("echo", request["text"]);
          return base::Value(result.get());
        },
        "native-test");
    require(server.isListening(), "actual server listens without JUCE");
    const auto request = [&](base::Text text) {
      auto work = std::async(std::launch::async, [&, text] {
        base::StreamingSocket socket;
        require(socket.connect("127.0.0.1", port, 1000),
                "native client connects");
        require(socket.write(text.toRawUTF8(), int(text.getNumBytesAsUTF8())) ==
                    int(text.getNumBytesAsUTF8()),
                "native client sends request");
        require(socket.waitUntilReady(true, 3000) > 0,
                "native client receives response");
        char bytes[4096];
        const int count = socket.read(bytes, sizeof(bytes), false);
        return count > 0 ? base::Text::fromUTF8(bytes, count) : base::Text{};
      });
      const auto end =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (work.wait_for(std::chrono::milliseconds(0)) !=
                 std::future_status::ready &&
             std::chrono::steady_clock::now() < end) {
        base::EventLoop::dispatchPending();
        base::Thread::sleep(1);
      }
      return work.get();
    };
    auto answer = base::JSON::parse(
        request("{\"token\":\"native-test\",\"id\":42,\"text\":\"hello\"}\n"));
    require(bool(answer["ok"]) && int(answer["id"]) == 42 &&
                answer["echo"].toString() == "hello" && calls == 1,
            "actual server dispatch, id and payload");
    answer = base::JSON::parse(request("{\"token\":\"wrong\"}\n"));
    require(!bool(answer["ok"]) && calls == 1,
            "invalid token is rejected before dispatch");
    require(request("POST / HTTP/1.1\r\n\r\n").isEmpty() && calls == 1,
            "browser HTTP requests are rejected");
    std::cout << "Native loopback socket and actual authenticated control "
                 "dispatch passed without JUCE\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
