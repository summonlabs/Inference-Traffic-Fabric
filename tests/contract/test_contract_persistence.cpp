// Inference Traffic Fabric - promises of the durable state that were once broken.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#include <string>
#include <vector>

#include "contract/contract_fabric.hpp"

namespace {

using namespace itf;
using namespace itf::contract;

/// Through the canonical encoding, as a snapshot file would carry it.
Result<PersistedCoordinatorState> through_a_file(const PersistedCoordinatorState& state) {
  Writer writer(1U << 24);
  state.encode_into(writer);
  if (!writer.ok()) return Result<PersistedCoordinatorState>::failure(writer.fail_code(), "encode");
  Reader reader(ByteSpan(writer.buffer().data(), writer.buffer().size()), 1U << 24);
  return PersistedCoordinatorState::decode_from(reader);
}

/// One restart: what `before` holds is written, read and booted by `after`.
bool restart(const Coordinator& before, Coordinator& after) {
  const auto state = before.export_state();
  if (!ITF_CHECK(state.ok())) return false;
  const auto loaded = through_a_file(state.value());
  return ITF_CHECK_STATUS_OK(loaded.status()) && ITF_CHECK_STATUS_OK(after.boot_from(loaded.value()).status());
}

ITF_TEST(a_request_without_an_attempt_survives_two_restarts) {
  VirtualClock clock(kSecond);
  Coordinator first(plain_config(), &clock);
  Coordinator second(plain_config(), &clock);
  Coordinator third(plain_config(), &clock);
  ITF_REQUIRE(first.boot_fresh().ok());
  ITF_REQUIRE(first.register_request(request_id(1)).ok());
  ITF_REQUIRE(restart(first, second));
  ITF_REQUIRE(restart(second, third));
  ITF_CHECK(third.request_record(request_id(1)).has_value());
}

ITF_TEST(a_request_cancelled_before_its_first_attempt_is_restored) {
  VirtualClock clock(kSecond);
  Coordinator first(plain_config(), &clock);
  Coordinator second(plain_config(), &clock);
  ITF_REQUIRE(first.boot_fresh().ok());
  ITF_REQUIRE(first.register_request(request_id(1)).ok());
  ITF_REQUIRE_STATUS_OK(first.cancel_request(request_id(1), ReasonCode::Cancelled));
  ITF_REQUIRE(restart(first, second));
  const auto record = second.request_record(request_id(1));
  ITF_REQUIRE(record.has_value());
  ITF_CHECK_EQ(record->lifecycle, RequestLifecycle::Cancelled);
}

ITF_TEST(the_oldest_history_goes_first_also_after_a_restart) {
  CoordinatorConfig config = plain_config();
  config.limits.ledger.max_retained_terminal_requests = 3;
  VirtualClock clock(kSecond);
  Coordinator first(config, &clock);
  Coordinator second(config, &clock);
  ITF_REQUIRE(first.boot_fresh().ok());
  for (std::uint64_t index = 1; index <= 3; ++index) {
    ITF_REQUIRE(first.register_request(request_id(index)).ok());
    ITF_REQUIRE_STATUS_OK(first.cancel_request(request_id(index), ReasonCode::Cancelled));
  }
  ITF_REQUIRE(restart(first, second));
  ITF_REQUIRE(second.register_request(request_id(4)).ok());
  ITF_REQUIRE_STATUS_OK(second.cancel_request(request_id(4), ReasonCode::Cancelled));
  ITF_CHECK(!second.request_record(request_id(1)).has_value());
  ITF_CHECK(second.request_record(request_id(3)).has_value());
}

ITF_TEST(a_document_that_cannot_be_opened_is_not_absent) {
  const std::string directory = itf::test::make_temp_dir("contract-locked");
  // A directory stands where the document should be: something is there.
  const StatusCode found = SnapshotStore(directory).load().code();
  const StatusCode missing = SnapshotStore(directory + "/none.bin").load().code();
  itf::test::remove_dir(directory);
  ITF_CHECK(found != StatusCode::NotFound);
  ITF_CHECK_EQ(missing, StatusCode::NotFound);
}

ITF_TEST(the_document_does_not_depend_on_the_order_of_registration) {
  std::vector<std::uint8_t> documents[2];
  for (int run = 0; run < 2; ++run) {
    VirtualClock clock(kSecond);
    Coordinator coordinator(plain_config(), &clock);
    ITF_REQUIRE(coordinator.boot_fresh().ok());
    for (std::uint64_t index = 1; index <= 40; ++index) {
      ITF_REQUIRE(coordinator.register_request(request_id(run == 0 ? index : 41 - index)).ok());
    }
    const auto state = coordinator.export_state();
    ITF_REQUIRE(state.ok());
    Writer writer(1U << 24);
    state.value().encode_into(writer);
    ITF_REQUIRE(writer.ok());
    documents[run] = writer.buffer();
  }
  ITF_CHECK(documents[0] == documents[1]);
}

/// A valid document with one request in progress, changed by the caller, must
/// be refused when it is booted.
template <class Change>
void require_refused(Change change) {
  VirtualClock clock(kSecond);
  Coordinator source(plain_config(), &clock);
  ITF_REQUIRE(source.boot_fresh().ok());
  ITF_REQUIRE(source.set_model_generation(kModelHash, std::nullopt).ok());
  ITF_REQUIRE(source.advance_state_generation(kStateHash, std::nullopt).ok());
  ITF_REQUIRE(source.register_request(request_id(1)).ok());
  ITF_REQUIRE(source.register_attempt(request_id(1), attempt_id(1), kModelHash).ok());
  auto exported = source.export_state();
  ITF_REQUIRE(exported.ok());
  PersistedCoordinatorState state = exported.value();
  Coordinator accepted(plain_config(), &clock);
  ITF_REQUIRE(accepted.boot_from(state).ok());
  change(state);
  Coordinator refused(plain_config(), &clock);
  ITF_CHECK_STATUS_CODE(refused.boot_from(state).status(), StatusCode::MalformedInput);
  ITF_CHECK(!refused.request_record(request_id(1)).has_value());
}

ITF_TEST(a_registry_that_repeats_a_model_is_refused) {
  require_refused([](PersistedCoordinatorState& state) {
    state.models.push_back(state.models.front());
    state.models.back().generation = ModelGeneration::from(7);
  });
}

ITF_TEST(a_registry_that_repeats_a_state_is_refused) {
  require_refused([](PersistedCoordinatorState& state) {
    state.states.push_back(state.states.front());
    state.states.back().generation = StateGeneration::from(7);
  });
}

ITF_TEST(an_epoch_that_was_never_established_is_refused) {
  require_refused([](PersistedCoordinatorState& state) { state.epoch = CoordinatorEpoch(); });
}

ITF_TEST(an_epoch_without_a_successor_is_refused) {
  require_refused([](PersistedCoordinatorState& state) { state.epoch = CoordinatorEpoch::from(UINT64_MAX); });
}

ITF_TEST(the_current_attempt_is_one_of_the_attempts) {
  require_refused([](PersistedCoordinatorState& state) {
    state.interrupted_requests.front().current_attempt = attempt_id(99);
  });
}

ITF_TEST(a_finished_request_among_the_live_ones_is_refused) {
  require_refused([](PersistedCoordinatorState& state) {
    state.interrupted_requests.front().lifecycle = RequestLifecycle::Cancelled;
  });
}

}  // namespace

int main(int argc, char** argv) { return itf::test::run_all("test_contract_persistence", argc, argv); }
