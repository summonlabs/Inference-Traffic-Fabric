// Inference Traffic Fabric - a small fabric for the contract cases.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#ifndef ITF_TESTS_CONTRACT_FABRIC_HPP
#define ITF_TESTS_CONTRACT_FABRIC_HPP

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

#include "itf/coordinator.hpp"
#include "itf/persistence.hpp"
#include "support/test.hpp"
#include "support/test_support.hpp"

namespace itf::contract {

inline constexpr std::uint64_t kModelHash = 0x1580000000000001ULL;
inline constexpr std::uint64_t kStateHash = 0x1580000000000002ULL;
inline constexpr std::int64_t kSecond = 1000000000LL;
inline constexpr std::uint64_t kHour = 3600ULL * 1000000000ULL;

inline CoordinatorConfig plain_config() {
  CoordinatorConfig config;
  config.boot_seed = 158;
  return config;
}

inline RequestId request_id(std::uint64_t index) { return test::make_request_id(158, index); }
inline AttemptId attempt_id(std::uint64_t index) { return test::make_attempt_id(158, index); }

/// The rule of one class, changed by the caller.
template <class Change>
void change_rule(CoordinatorConfig& config, TrafficClass traffic, Change change) {
  ClassPolicyRule rule = config.policy.rule(traffic);
  change(rule);
  (void)config.policy.set_rule(traffic, rule);
}

class Fabric {
 public:
  explicit Fabric(CoordinatorConfig config = plain_config()) : coordinator(config, &clock) {
    (void)coordinator.boot_fresh();
    publish_topology(false);
    (void)coordinator.set_model_generation(kModelHash, std::nullopt);
    (void)coordinator.advance_state_generation(kStateHash, std::nullopt);
  }

  void publish_topology(bool congested) {
    TopologyEvidence evidence;
    evidence.provenance = EvidenceProvenance::Synthetic;
    evidence.node_count = 2;
    evidence.link_count = 1;
    evidence.max_age_nanos = kHour;
    evidence.congestion_signalled = congested;
    (void)coordinator.publish_topology(evidence);
  }

  /// Registers a request with its first attempt, route and SLO contract.
  bool admit(std::uint64_t index, std::uint64_t budget_nanos = kHour) {
    const RequestId request = request_id(index);
    const AttemptId attempt = attempt_id(index);
    return coordinator.register_request(request).ok() &&
           coordinator.register_attempt(request, attempt, kModelHash).ok() &&
           coordinator.issue_route_decision(request, attempt, 1, true, true).ok() &&
           coordinator.register_slo_contract(request, budget_nanos, 0, 200).ok();
  }

  bool advance_to(std::uint64_t index, ServingStage target) {
    static constexpr ServingStage kPath[] = {ServingStage::Admitted, ServingStage::PrefillQueued,
                                             ServingStage::PrefillRunning, ServingStage::DecodeQueued,
                                             ServingStage::DecodeRunning};
    for (const ServingStage stage : kPath) {
      if (!coordinator.advance_stage(request_id(index), attempt_id(index), stage).ok()) return false;
      if (stage == target) return true;
    }
    return false;
  }

  [[nodiscard]] TrafficRequest serving(std::uint64_t index, TrafficClass traffic,
                                       std::uint64_t bytes = 4096) const {
    TrafficRequest message;
    TrafficSubject subject;
    subject.kind = SubjectKind::Serving;
    subject.request = request_id(index);
    subject.attempt = attempt_id(index);
    subject.request_generation = RequestGeneration::from(1);
    message.subject = subject;
    message.declared_class = traffic;
    message.payload_bytes = bytes;
    return message;
  }

  [[nodiscard]] static TransferRegistration transfer(std::uint64_t index, TrafficClass traffic,
                                                     std::uint64_t bytes = 4096) {
    TransferRegistration registration;
    registration.id = test::make_transfer_id(158, index);
    registration.state_hash = kStateHash;
    registration.model_hash = kModelHash;
    registration.payload_bytes = bytes;
    registration.declared_class = traffic;
    return registration;
  }

  [[nodiscard]] static TrafficRequest moving(const TransferRegistration& registration) {
    TrafficRequest message;
    TrafficSubject subject;
    subject.kind = SubjectKind::Transfer;
    subject.transfer = registration.id;
    message.subject = subject;
    message.declared_class = registration.declared_class;
    message.payload_bytes = registration.payload_bytes;
    return message;
  }

  /// Registers and asks for one transfer. Unauthorized by default.
  TransferAuthorization authorize(const TransferRegistration& registration) {
    if (!ITF_CHECK(coordinator.register_transfer(registration).ok())) return {};
    return ask(registration);
  }

  TransferAuthorization ask(const TransferRegistration& registration) {
    const auto authorization = coordinator.authorize_transfer(moving(registration));
    return ITF_CHECK(authorization.ok()) ? authorization.value() : TransferAuthorization{};
  }

  VirtualClock clock{kSecond};
  Coordinator coordinator;
};

}  // namespace itf::contract

#endif  // ITF_TESTS_CONTRACT_FABRIC_HPP
