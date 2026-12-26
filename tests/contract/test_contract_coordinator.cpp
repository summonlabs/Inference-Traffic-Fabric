// Inference Traffic Fabric - promises of the coordinator that were once broken.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include "contract/contract_fabric.hpp"

namespace {

using namespace itf;
using namespace itf::contract;

ITF_TEST(a_transfer_is_refused_after_its_own_deadline) {
  Fabric fabric;
  TransferRegistration registration = Fabric::transfer(1, TrafficClass::ModelTransfer);
  registration.deadline = Instant::at(fabric.clock.now_nanos() + kSecond);
  ITF_REQUIRE(fabric.coordinator.register_transfer(registration).ok());
  fabric.clock.advance(2 * kSecond);
  ITF_CHECK_EQ(fabric.ask(registration).reason, ReasonCode::RejectedDeadlineExpired);
}

ITF_TEST(a_transfer_inherits_the_deadline_of_its_request) {
  Fabric fabric;
  ITF_REQUIRE(fabric.admit(1, static_cast<std::uint64_t>(kSecond)));
  TransferRegistration registration = Fabric::transfer(1, TrafficClass::KvTransfer);
  registration.request = request_id(1);
  registration.attempt = attempt_id(1);
  ITF_REQUIRE(fabric.coordinator.register_transfer(registration).ok());
  fabric.clock.advance(2 * kSecond);
  ITF_CHECK_EQ(fabric.ask(registration).reason, ReasonCode::RejectedDeadlineExpired);
}

ITF_TEST(the_largest_latency_budget_is_no_expired_deadline) {
  Fabric fabric;
  ITF_REQUIRE(fabric.admit(1, UINT64_MAX));
  ITF_REQUIRE(fabric.advance_to(1, ServingStage::Admitted));
  const Decision decision = fabric.coordinator.evaluate(fabric.serving(1, TrafficClass::RequestIngress));
  ITF_CHECK_EQ(decision.reason, ReasonCode::Admitted);
}

ITF_TEST(conservative_treatment_survives_a_later_rule) {
  CoordinatorConfig config = plain_config();
  config.policy.set_allow_unknown_stage(true);
  change_rule(config, TrafficClass::Unknown, [](ClassPolicyRule& rule) {
    rule.enabled = true;
    rule.priority = PriorityClass::Standard;
    rule.pacing = PacingClass::Paced;
    rule.integrity = IntegrityClass::Checksum;
    rule.isolation = IsolationDomain::Interactive;
    rule.reserved_weight = 50;
    rule.requires_deadline = true;
  });
  Fabric fabric(config);
  ITF_REQUIRE(fabric.coordinator.register_request(request_id(1)).ok());
  ITF_REQUIRE(fabric.coordinator.register_attempt(request_id(1), attempt_id(1), kModelHash).ok());
  const Decision decision = fabric.coordinator.evaluate(fabric.serving(1, TrafficClass::Unknown));
  ITF_CHECK_EQ(decision.outcome, DecisionOutcome::Degraded);
  ITF_CHECK_EQ(decision.reason, ReasonCode::AdmittedConservative);
  ITF_CHECK_EQ(decision.treatment.isolation, IsolationDomain::Background);
  ITF_CHECK_EQ(decision.treatment.pacing, PacingClass::BestEffort);
  ITF_CHECK_EQ(decision.treatment.reserved_weight, 0U);
}

ITF_TEST(a_byte_count_that_wraps_does_not_pass_the_bulk_limit) {
  Fabric fabric;
  ITF_REQUIRE(fabric.authorize(Fabric::transfer(1, TrafficClass::ModelTransfer)).authorized);
  ITF_REQUIRE(fabric.admit(1));
  ITF_REQUIRE(fabric.advance_to(1, ServingStage::DecodeRunning));
  const Decision decision =
      fabric.coordinator.evaluate(fabric.serving(1, TrafficClass::SpeculativeBranch, UINT64_MAX));
  ITF_CHECK_EQ(decision.reason, ReasonCode::DeferredBulkCapacity);
}

ITF_TEST(a_transfer_waits_for_bulk_room_whatever_size_the_request_repeats) {
  CoordinatorConfig config = plain_config();
  config.policy.set_bulk_in_flight_cap_bytes(8192);
  Fabric fabric(config);
  const TransferRegistration first = Fabric::transfer(1, TrafficClass::ModelTransfer, 8192);
  const TransferRegistration second = Fabric::transfer(2, TrafficClass::ModelTransfer, 8192);
  ITF_REQUIRE(fabric.authorize(first).authorized);
  ITF_REQUIRE(fabric.coordinator.register_transfer(second).ok());
  TrafficRequest silent = Fabric::moving(second);
  silent.payload_bytes = 0;
  const auto waiting = fabric.coordinator.authorize_transfer(silent);
  ITF_REQUIRE(waiting.ok());
  ITF_CHECK_EQ(waiting.value().reason, ReasonCode::DeferredBulkCapacity);
  // It was told to wait, not refused for good.
  ITF_REQUIRE_STATUS_OK(fabric.coordinator.complete_transfer(first.id, 8192));
  ITF_CHECK(fabric.ask(second).authorized);
}

ITF_TEST(a_transfer_flow_counts_as_the_registered_size) {
  CoordinatorConfig config = plain_config();
  config.policy.set_bulk_in_flight_cap_bytes(8192);
  Fabric fabric(config);
  const TransferRegistration first = Fabric::transfer(1, TrafficClass::ModelTransfer, 8192);
  ITF_REQUIRE(fabric.coordinator.register_transfer(first).ok());
  const Decision decision = fabric.coordinator.evaluate(Fabric::moving(first));
  ITF_REQUIRE(fabric.coordinator.open_flow(decision, 0).ok());
  ITF_CHECK(!fabric.authorize(Fabric::transfer(2, TrafficClass::ModelTransfer, 8192)).authorized);
}

ITF_TEST(transfer_flows_stay_under_the_flow_limit) {
  CoordinatorConfig config = plain_config();
  config.limits.ledger.max_active_flows_total = 2;
  Fabric fabric(config);
  ITF_REQUIRE(fabric.authorize(Fabric::transfer(1, TrafficClass::ModelTransfer)).authorized);
  ITF_REQUIRE(fabric.authorize(Fabric::transfer(2, TrafficClass::ModelTransfer)).authorized);
  ITF_CHECK(!fabric.authorize(Fabric::transfer(3, TrafficClass::ModelTransfer)).authorized);
  ITF_CHECK_STATUS_OK(fabric.coordinator.verify_invariants());
}

ITF_TEST(a_decision_that_was_never_issued_opens_nothing) {
  Fabric fabric;
  ITF_REQUIRE(fabric.admit(1));
  ITF_REQUIRE(fabric.advance_to(1, ServingStage::Admitted));
  Decision decision = fabric.coordinator.evaluate(fabric.serving(1, TrafficClass::RequestIngress));
  ITF_REQUIRE(decision.permits_traffic());
  decision.authority.sequence = AuthoritySequence::from(decision.authority.sequence.value() + 1000);
  ITF_CHECK_STATUS_CODE(fabric.coordinator.open_flow(decision, 64).status(), StatusCode::StaleAuthority);
}

ITF_TEST(asking_again_does_not_start_a_transfer_twice) {
  Fabric fabric;
  const TransferRegistration registration = Fabric::transfer(1, TrafficClass::ModelTransfer);
  const TransferAuthorization first = fabric.authorize(registration);
  ITF_REQUIRE(first.authorized);
  ITF_REQUIRE_STATUS_OK(fabric.coordinator.start_transfer(registration.id, first));
  const TransferAuthorization again = fabric.ask(registration);
  ITF_CHECK(again.authorized);
  ITF_CHECK(again.flow == first.flow);
  ITF_CHECK_EQ(fabric.coordinator.accounting().transfers_started, 1ULL);
}

ITF_TEST(only_a_transfer_that_ends_is_counted_as_refused) {
  Fabric fabric;
  const TransferRegistration registration = Fabric::transfer(1, TrafficClass::ModelTransfer);
  ITF_REQUIRE(fabric.authorize(registration).authorized);
  ITF_REQUIRE_STATUS_OK(fabric.coordinator.complete_transfer(registration.id, 4096));
  ITF_CHECK(!fabric.ask(registration).authorized);                                    // already completed
  ITF_CHECK(!fabric.ask(Fabric::transfer(2, TrafficClass::ModelTransfer)).authorized);  // never registered
  ITF_CHECK_EQ(fabric.coordinator.accounting().transfers_refused, 0ULL);
}

ITF_TEST(a_transfer_that_ends_with_its_request_is_counted) {
  Fabric fabric;
  ITF_REQUIRE(fabric.admit(1));
  TransferRegistration registration = Fabric::transfer(1, TrafficClass::KvTransfer);
  registration.request = request_id(1);
  ITF_REQUIRE(fabric.authorize(registration).authorized);
  ITF_REQUIRE_STATUS_OK(fabric.coordinator.cancel_request(request_id(1), ReasonCode::Cancelled));
  const AccountingSnapshot snapshot = fabric.coordinator.accounting();
  ITF_CHECK_EQ(snapshot.transfers_started, 1ULL);
  ITF_CHECK_EQ(snapshot.transfers_refused, 1ULL);
}

ITF_TEST(the_granted_integrity_is_owed_at_completion) {
  Fabric fabric;
  TransferRegistration registration = Fabric::transfer(1, TrafficClass::ModelTransfer);
  registration.required_integrity = IntegrityClass::Checksum;
  const TransferAuthorization authorization = fabric.authorize(registration);
  ITF_REQUIRE(authorization.authorized);
  ITF_REQUIRE(authorization.integrity == IntegrityClass::ChecksumAndVerify);
  ITF_CHECK_STATUS_CODE(fabric.coordinator.complete_transfer(registration.id, 0),
                        StatusCode::IntegrityMismatch);
}

ITF_TEST(a_transfer_is_not_completed_under_a_later_state_generation) {
  Fabric fabric;
  const TransferRegistration registration = Fabric::transfer(1, TrafficClass::ModelTransfer);
  ITF_REQUIRE(fabric.authorize(registration).authorized);
  ITF_REQUIRE(fabric.coordinator.advance_state_generation(kStateHash, std::nullopt).ok());
  ITF_CHECK_STATUS_CODE(fabric.coordinator.complete_transfer(registration.id, 4096),
                        StatusCode::StaleGeneration);
  ITF_CHECK_EQ(fabric.coordinator.accounting().transfers_completed, 0ULL);
}

ITF_TEST(a_transfer_is_not_completed_under_a_later_model_generation) {
  Fabric fabric;
  const TransferRegistration registration = Fabric::transfer(1, TrafficClass::ModelTransfer);
  ITF_REQUIRE(fabric.authorize(registration).authorized);
  ITF_REQUIRE(fabric.coordinator.set_model_generation(kModelHash, std::nullopt).ok());
  ITF_CHECK_STATUS_CODE(fabric.coordinator.complete_transfer(registration.id, 4096),
                        StatusCode::StaleGeneration);
  ITF_CHECK_EQ(fabric.coordinator.accounting().transfers_completed, 0ULL);
}

ITF_TEST(a_transfer_admitted_by_the_guard_is_counted_as_such) {
  CoordinatorConfig config = plain_config();
  change_rule(config, TrafficClass::ModelTransfer, [](ClassPolicyRule& rule) {
    rule.starvation_protected = true;
    rule.max_defer_count = 2;
  });
  Fabric fabric(config);
  fabric.publish_topology(true);
  const TransferRegistration registration = Fabric::transfer(1, TrafficClass::ModelTransfer);
  ITF_CHECK_EQ(fabric.authorize(registration).reason, ReasonCode::DeferredCongestion);
  ITF_CHECK_EQ(fabric.ask(registration).reason, ReasonCode::AdmittedStarvationGuard);
  const AccountingSnapshot snapshot = fabric.coordinator.accounting();
  ITF_CHECK_EQ(snapshot.per_class[static_cast<std::size_t>(TrafficClass::ModelTransfer)].starvation_admissions,
               1U);
}

ITF_TEST(restored_topology_is_given_no_grace) {
  CoordinatorConfig config = plain_config();
  config.policy.set_stale_evidence_grace_nanos(kHour);
  Fabric before(config);
  const auto durable = before.coordinator.export_state();
  ITF_REQUIRE(durable.ok());
  Fabric after(config);
  after.clock.advance(kSecond);
  ITF_REQUIRE(after.coordinator.boot_from(durable.value()).ok());
  ITF_REQUIRE(after.coordinator.revalidate_model_generation(kModelHash).ok());
  ITF_REQUIRE(after.admit(1));
  ITF_REQUIRE(after.advance_to(1, ServingStage::PrefillQueued));
  const Decision decision = after.coordinator.evaluate(after.serving(1, TrafficClass::PrefillInput));
  ITF_CHECK_EQ(decision.reason, ReasonCode::RejectedRevalidationRequired);
}

ITF_TEST(a_replaced_attempt_starts_no_transfer) {
  Fabric fabric;
  ITF_REQUIRE(fabric.admit(1));
  ITF_REQUIRE(fabric.coordinator.replace_attempt(request_id(1), attempt_id(1), attempt_id(2), kModelHash).ok());
  TransferRegistration registration = Fabric::transfer(1, TrafficClass::KvTransfer);
  registration.request = request_id(1);
  registration.attempt = attempt_id(1);
  ITF_CHECK_STATUS_CODE(fabric.coordinator.register_transfer(registration).status(),
                        StatusCode::StaleGeneration);
}

ITF_TEST(a_retried_request_ends_what_the_first_attempt_had_open) {
  Fabric fabric;
  ITF_REQUIRE(fabric.admit(1));
  ITF_REQUIRE(fabric.advance_to(1, ServingStage::Admitted));
  const Decision decision = fabric.coordinator.evaluate(fabric.serving(1, TrafficClass::RequestIngress));
  ITF_REQUIRE(fabric.coordinator.open_flow(decision, 64).ok());
  ITF_REQUIRE(fabric.coordinator.register_attempt(request_id(1), attempt_id(2), kModelHash).ok());
  ITF_CHECK_EQ(fabric.coordinator.accounting().active_flows_total, 0U);
  ITF_CHECK_STATUS_OK(fabric.coordinator.verify_invariants());
}

ITF_TEST(a_subject_of_an_earlier_request_generation_is_refused) {
  Fabric fabric;
  ITF_REQUIRE(fabric.admit(1));
  ITF_REQUIRE(fabric.coordinator.replace_attempt(request_id(1), attempt_id(1), attempt_id(2), kModelHash).ok());
  ITF_REQUIRE_STATUS_OK(
      fabric.coordinator.advance_stage(request_id(1), attempt_id(2), ServingStage::Admitted));
  TrafficRequest message = fabric.serving(1, TrafficClass::Control);
  message.subject->attempt = attempt_id(2);
  ITF_CHECK_EQ(fabric.coordinator.evaluate(message).reason, ReasonCode::RejectedStaleRequestGeneration);
  message.subject->request_generation = RequestGeneration::from(2);
  ITF_CHECK(fabric.coordinator.evaluate(message).permits_traffic());
}

ITF_TEST(a_fresh_boot_reports_no_topology) {
  Fabric fabric;
  ITF_REQUIRE(fabric.coordinator.boot_fresh().ok());
  ITF_CHECK(fabric.coordinator.status().topology_generation.is_unset());
}

ITF_TEST(evidence_for_a_large_fabric_is_accepted) {
  Fabric fabric;
  TopologyEvidence evidence;
  evidence.provenance = EvidenceProvenance::Measured;
  evidence.node_count = 65536;
  evidence.accelerator_count = 524288;
  evidence.link_count = 131072;
  ITF_CHECK_STATUS_OK(fabric.coordinator.publish_topology(evidence).status());
}

ITF_TEST(refused_bytes_do_not_wrap) {
  Fabric fabric;
  for (int i = 0; i < 2; ++i) {
    ITF_CHECK(!fabric.coordinator.evaluate(fabric.serving(9, TrafficClass::DecodeStream, UINT64_MAX))
                   .permits_traffic());
  }
  const AccountingSnapshot snapshot = fabric.coordinator.accounting();
  ITF_CHECK_EQ(snapshot.per_class[static_cast<std::size_t>(TrafficClass::DecodeStream)].bytes_rejected,
               UINT64_MAX);
}

}  // namespace

int main(int argc, char** argv) { return itf::test::run_all("test_contract_coordinator", argc, argv); }
