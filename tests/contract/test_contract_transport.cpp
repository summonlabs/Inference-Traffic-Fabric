// Inference Traffic Fabric - promises of the transport that were once broken.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "itf/client.hpp"
#include "itf/coordinator.hpp"
#include "itf/crc32c.hpp"
#include "itf/session.hpp"
#include "support/test.hpp"

namespace {

using namespace itf;

constexpr const char* kToken = "contract-secret";
constexpr std::int64_t kMillisecond = 1000000LL;

/// Numbers its answers to heartbeats; the first one can be made to take long.
/// An accounting query is answered with a full snapshot.
class CountingHandler final : public net::MessageHandler {
 public:
  explicit CountingHandler(int first_answer_ms) : first_answer_ms_(first_answer_ms) {}

  Result<std::vector<std::uint8_t>> handle(Context&, wire::MessageType type, ByteSpan) override {
    Writer writer;
    if (type == wire::MessageType::AccountingQuery) {
      wire::AccountingResponseMessage{}.encode(writer);
      return Result<std::vector<std::uint8_t>>::success(writer.take());
    }
    const int number = ++answers_;
    if (number == 1) std::this_thread::sleep_for(std::chrono::milliseconds(first_answer_ms_));
    wire::SimpleAck ack;
    ack.detail = std::to_string(number);
    ack.encode(writer);
    return Result<std::vector<std::uint8_t>>::success(writer.take());
  }

 private:
  int first_answer_ms_;
  std::atomic<int> answers_{0};
};

net::ServerConfig server_config() {
  net::ServerConfig config;
  config.auth_token = kToken;
  return config;
}

net::ClientConfig client_config(const net::Server& server) {
  net::ClientConfig config;
  config.port = server.bound_port();
  config.auth_token = kToken;
  return config;
}

ITF_TEST(a_late_answer_is_not_the_answer_to_the_next_question) {
  CountingHandler handler(300);
  net::Server server(server_config(), &handler);
  ITF_REQUIRE_STATUS_OK(server.start());
  net::ClientConfig config = client_config(server);
  config.io_timeout_nanos = 100 * kMillisecond;
  auto client = net::Client::connect(config);
  ITF_REQUIRE(client.ok());
  ITF_CHECK_STATUS_CODE(client.value().heartbeat().status(), StatusCode::NotFound);  // given up on
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  const auto second = client.value().heartbeat();
  ITF_REQUIRE_STATUS_OK(second.status());
  ITF_CHECK_EQ(second.value().detail, std::string("2"));
}

ITF_TEST(a_frame_that_pauses_is_read_to_its_end) {
  CountingHandler handler(0);
  net::ServerConfig config = server_config();
  config.io_timeout_nanos = 50 * kMillisecond;
  net::Server server(config, &handler);
  ITF_REQUIRE_STATUS_OK(server.start());

  wire::HelloRequest hello;
  hello.peer_name = "slow-peer";
  hello.auth_token = kToken;
  hello.client_boot = BootId(1, 2);
  hello.max_frame_payload = 4096;
  Writer writer;
  hello.encode(writer);
  const ByteSpan body(writer.buffer().data(), writer.buffer().size());
  std::vector<std::uint8_t> bytes(wire::kHeaderBytes, 0);
  wire::FrameHeader header;
  header.type = wire::MessageType::HelloRequest;
  header.payload_length = static_cast<std::uint32_t>(body.size());
  header.sequence = 1;
  header.payload_crc32c = Crc32c::compute(body);
  wire::encode_header(header, MutableByteSpan(bytes.data(), bytes.size()));
  for (const std::uint8_t byte : body) bytes.push_back(byte);

  auto stream = net::TcpStream::connect("127.0.0.1", server.bound_port(), 5000 * kMillisecond);
  ITF_REQUIRE(stream.ok());
  // Once inside the header, once inside the body.
  const std::size_t cuts[] = {0, 10, wire::kHeaderBytes + 7, bytes.size()};
  for (std::size_t part = 0; part + 1 < std::size(cuts); ++part) {
    ITF_REQUIRE_STATUS_OK(
        stream.value().write_all(ByteSpan(bytes.data() + cuts[part], cuts[part + 1] - cuts[part])));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  std::vector<std::uint8_t> reply(wire::kHeaderBytes, 0);
  ITF_REQUIRE_STATUS_OK(
      stream.value().read_exact(MutableByteSpan(reply.data(), reply.size()), 5000 * kMillisecond));
  const auto answer = wire::decode_header(ByteSpan(reply.data(), reply.size()), 4096);
  ITF_REQUIRE(answer.ok());
  ITF_CHECK_EQ(answer.value().type, wire::MessageType::HelloResponse);
}

ITF_TEST(an_answer_above_the_negotiated_limit_is_refused_and_the_session_goes_on) {
  CountingHandler handler(0);
  net::Server server(server_config(), &handler);
  ITF_REQUIRE_STATUS_OK(server.start());
  net::ClientConfig config = client_config(server);
  config.max_frame_payload = 400;
  auto client = net::Client::connect(config);
  ITF_REQUIRE_STATUS_OK(client.status());
  ITF_CHECK_STATUS_CODE(client.value().accounting().status(), StatusCode::BoundsExceeded);
  ITF_CHECK_STATUS_OK(client.value().heartbeat().status());
}

ITF_TEST(a_host_name_is_no_loopback_address) {
  ITF_CHECK(net::is_loopback_address("127.0.0.1"));
  ITF_CHECK(!net::is_loopback_address("127.example.org"));
}

}  // namespace

int main(int argc, char** argv) { return itf::test::run_all("test_contract_transport", argc, argv); }
