// Inference Traffic Fabric - promises of the request ledger that were once broken.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include "contract/contract_fabric.hpp"
#include "itf/ledger.hpp"

namespace {

using namespace itf;
using namespace itf::contract;

bool bind(RequestLedger& ledger, std::uint64_t attempt) {
  return ledger
      .register_attempt(request_id(1), attempt_id(attempt), 0, ModelGeneration(), RouteDecisionGeneration(), 1)
      .ok();
}

/// A ledger as it is after a restart: one request that was in progress.
bool restore_interrupted(RequestLedger& ledger) {
  RequestLedger before;
  if (!before.register_request(request_id(1), 1).ok() || !bind(before, 1)) return false;
  const auto record = before.snapshot_request(request_id(1));
  return record.has_value() && ledger.restore_record(*record).ok();
}

ITF_TEST(an_attempt_from_before_the_restart_does_not_get_its_identity_back) {
  RequestLedger ledger;
  ITF_REQUIRE(restore_interrupted(ledger));
  ITF_CHECK_STATUS_CODE(ledger.revalidate_request(request_id(1), attempt_id(1), 2).status(),
                        StatusCode::AlreadyExists);
  ITF_CHECK(ledger.revalidate_request(request_id(1), attempt_id(2), 3).ok());
}

ITF_TEST(an_attempt_from_before_the_restart_cannot_fail_the_request) {
  RequestLedger ledger;
  ITF_REQUIRE(restore_interrupted(ledger));
  ITF_CHECK_STATUS_CODE(
      ledger.fail_attempt(request_id(1), attempt_id(1), ReasonCode::AttemptFailed, 2).status(),
      StatusCode::RevalidationRequired);
  ITF_CHECK(!is_terminal(ledger.snapshot_request(request_id(1))->lifecycle));
}

ITF_TEST(an_interrupted_request_is_revalidated_before_it_is_replanned) {
  RequestLedger ledger;
  ITF_REQUIRE(restore_interrupted(ledger));
  ITF_CHECK_STATUS_CODE(
      ledger.supersede_attempt(request_id(1), attempt_id(1), attempt_id(2), 2).status(),
      StatusCode::RevalidationRequired);
}

ITF_TEST(a_replaced_attempt_does_not_repeat_the_commit_of_another) {
  RequestLedger ledger;
  ITF_REQUIRE(ledger.register_request(request_id(1), 1).ok());
  ITF_REQUIRE(bind(ledger, 1));
  ITF_REQUIRE(ledger.supersede_attempt(request_id(1), attempt_id(1), attempt_id(2), 2).ok());
  CompletionPublication publication;
  publication.request = request_id(1);
  publication.attempt = attempt_id(2);
  ITF_REQUIRE(ledger.publish_completion(publication, 3).value().committed());
  publication.attempt = attempt_id(1);
  const auto late = ledger.publish_completion(publication, 4);
  ITF_REQUIRE(late.ok());
  ITF_CHECK(late.value().refused());
  ITF_CHECK_EQ(late.value().reason, ReasonCode::RejectedStaleAttempt);
}

ITF_TEST(a_displaced_attempt_is_recorded_as_superseded) {
  RequestLedger ledger;
  ITF_REQUIRE(ledger.register_request(request_id(1), 1).ok());
  ITF_REQUIRE(bind(ledger, 1));
  ITF_REQUIRE(bind(ledger, 2));
  const auto record = ledger.snapshot_request(request_id(1));
  ITF_REQUIRE(record.has_value());
  ITF_CHECK_EQ(record->attempts[0].lifecycle, AttemptLifecycle::Superseded);
  ITF_CHECK_EQ(ledger.accounting().attempts_superseded, 1ULL);
}

ITF_TEST(flow_bytes_are_recorded_for_the_attempt) {
  RequestLedger ledger;
  ITF_REQUIRE(ledger.register_request(request_id(1), 1).ok());
  ITF_REQUIRE(bind(ledger, 1));
  const auto flow = ledger.open_flow(request_id(1), attempt_id(1), TrafficClass::RequestIngress, 4096, 2);
  ITF_REQUIRE(flow.ok());
  ITF_REQUIRE_STATUS_OK(ledger.record_flow_bytes(flow.value(), 100, true));
  ITF_REQUIRE_STATUS_OK(ledger.record_flow_bytes(flow.value(), 30, false));
  const auto record = ledger.snapshot_request(request_id(1));
  ITF_CHECK_EQ(record->attempts[0].bytes_in, 100ULL);
  ITF_CHECK_EQ(record->attempts[0].bytes_out, 30ULL);
}

}  // namespace

int main(int argc, char** argv) { return itf::test::run_all("test_contract_ledger", argc, argv); }
