// Inference Traffic Fabric - promises of the coordinator service that were once broken.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include <string>
#include <vector>

#include "contract/contract_fabric.hpp"
#include "itf/client.hpp"
#include "service.hpp"

namespace {

using namespace itf;
using namespace itf::contract;

constexpr const char* kToken = "contract-secret";

/// A service on a loopback port whose clock belongs to the case. It starts far
/// from the clock of the client, as the clock of another host would.
struct Service {
  VirtualClock clock{900000000LL * kSecond};
  service::CoordinatorService coordinator;

  Service() : coordinator(make_config(), &clock) {}
  ~Service() { coordinator.stop(); }

  static service::ServiceConfig make_config() {
    service::ServiceConfig config;
    config.server.auth_token = kToken;
    return config;
  }

  Result<net::Client> connect() {
    const Status started = coordinator.start();
    if (!started.ok()) return Result<net::Client>::failure(started);
    net::ClientConfig config;
    config.port = coordinator.server().bound_port();
    config.auth_token = kToken;
    return net::Client::connect(config);
  }
};

bool prepare(net::Client& client) {
  TopologyEvidence evidence;
  evidence.provenance = EvidenceProvenance::Synthetic;
  evidence.node_count = 2;
  evidence.max_age_nanos = kHour;
  return client.publish_topology(evidence).ok() &&
         client.advance_model_generation(kModelHash, std::nullopt, false).ok() &&
         client.advance_state_generation(kStateHash, std::nullopt, false).ok();
}

TrafficRequest control_message() {
  TrafficRequest message;
  TrafficSubject subject;
  subject.kind = SubjectKind::Serving;
  subject.request = request_id(1);
  subject.attempt = attempt_id(1);
  subject.request_generation = RequestGeneration::from(1);
  message.subject = subject;
  message.declared_class = TrafficClass::Control;
  message.payload_bytes = 64;
  return message;
}

bool register_one(net::Client& client, std::uint64_t deadline_after_nanos) {
  return client.register_request(request_id(1), deadline_after_nanos).ok() &&
         client.register_attempt(request_id(1), attempt_id(1), 0).ok() &&
         client.advance_stage(request_id(1), attempt_id(1), ServingStage::Admitted).ok();
}

ITF_TEST(the_deadline_stated_at_registration_holds) {
  Service service;
  auto client = service.connect();
  ITF_REQUIRE_STATUS_OK(client.status());
  ITF_REQUIRE(register_one(client.value(), static_cast<std::uint64_t>(kSecond)));
  ITF_CHECK(client.value().evaluate(control_message()).value().permits_traffic());
  service.clock.advance(2 * kSecond);
  // Stating a later one afterwards does not extend it.
  TrafficRequest message = control_message();
  message.deadline_after_nanos = kHour;
  const auto decision = client.value().evaluate(message);
  ITF_REQUIRE_STATUS_OK(decision.status());
  ITF_CHECK_EQ(decision.value().reason, ReasonCode::RejectedDeadlineExpired);
}

ITF_TEST(a_deadline_leaves_the_client_as_a_duration) {
  Service service;
  auto client = service.connect();
  ITF_REQUIRE_STATUS_OK(client.status());
  ITF_REQUIRE(register_one(client.value(), 0));
  TrafficRequest message = control_message();
  message.deadline = Instant::at(steady_clock_singleton().now_nanos() + 3600LL * kSecond);
  const auto decision = client.value().evaluate(message);
  ITF_REQUIRE_STATUS_OK(decision.status());
  ITF_CHECK(decision.value().permits_traffic());
}

ITF_TEST(the_deadline_of_a_transfer_leaves_the_client_as_a_duration) {
  Service service;
  auto client = service.connect();
  ITF_REQUIRE_STATUS_OK(client.status());
  ITF_REQUIRE(prepare(client.value()));
  TransferRegistration registration = Fabric::transfer(1, TrafficClass::ModelTransfer);
  registration.deadline = Instant::at(steady_clock_singleton().now_nanos() + kSecond);
  ITF_REQUIRE_STATUS_OK(client.value().register_transfer(registration).status());
  service.clock.advance(2 * kSecond);
  const auto answer = client.value().authorize_transfer(Fabric::moving(registration));
  ITF_REQUIRE_STATUS_OK(answer.status());
  ITF_CHECK_EQ(answer.value().authorization.reason, ReasonCode::RejectedDeadlineExpired);
}

ITF_TEST(an_absolute_deadline_from_another_clock_is_refused) {
  Service service;
  auto client = service.connect();
  ITF_REQUIRE_STATUS_OK(client.status());
  ITF_REQUIRE(register_one(client.value(), 0));
  wire::EvaluateTrafficMessage body;
  body.request = control_message();
  body.request.deadline = Instant::at(1);
  Writer writer;
  body.encode(writer);
  ITF_REQUIRE(writer.ok());
  const auto answer = client.value().exchange(wire::MessageType::EvaluateTraffic,
                                              ByteSpan(writer.buffer().data(), writer.buffer().size()));
  ITF_CHECK_STATUS_CODE(answer.status(), StatusCode::MalformedInput);
}

ITF_TEST(a_service_limited_to_this_host_binds_no_other_address) {
  VirtualClock clock(kSecond);
  service::ServiceConfig config = Service::make_config();
  config.server.bind_host = "203.0.113.7";  // reserved for documentation, held by no host
  service::CoordinatorService coordinator(config, &clock);
  ITF_CHECK_STATUS_CODE(coordinator.start(), StatusCode::InvalidArgument);
}

/// The program must end with a usage error. One that accepts the value serves
/// until it is stopped, so it is ended here.
void require_usage_error(const std::string& option, const std::string& value) {
  auto child = itf::test::ChildProcess::spawn(
      itf::test::tool_path("itf_coordinator"),
      {"--port", "0", "--token", kToken, option, value});
  ITF_REQUIRE(child.ok());
  const bool ended =
      itf::test::wait_until([&child] { return !child.value().running(); }, 3000);
  if (!ITF_CHECK(ended)) {
    child.value().kill();
    return;
  }
  ITF_CHECK_EQ(child.value().wait(), 2);
}

ITF_TEST(an_idle_time_that_does_not_fit_is_refused) {
  require_usage_error("--idle-seconds", "18446744073709551615");
}

ITF_TEST(a_snapshot_interval_that_does_not_fit_is_refused) {
  require_usage_error("--snapshot-interval-ms", "18446744073709551615");
}

ITF_TEST(a_session_count_that_does_not_fit_is_refused) {
  require_usage_error("--max-sessions", "4294967296");
}

}  // namespace

int main(int argc, char** argv) { return itf::test::run_all("test_contract_service", argc, argv); }
