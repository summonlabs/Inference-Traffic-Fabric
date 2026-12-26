// Inference Traffic Fabric - identities of the rules an explanation names.
// Copyright 2026 Summon Software Labs.
// Licensed under the Apache License, Version 2.0.

#ifndef ITF_EXPLANATION_RULE_HPP
#define ITF_EXPLANATION_RULE_HPP

#include <cstdint>

namespace itf {

/// Stable identity of one rule application, so that an explanation survives
/// the wire and the durable format without carrying free text.
enum class ExplanationRule : std::uint16_t {
  Unknown = 0,
  AuthorityBinding = 1,
  RequestLookup = 2,
  StageResolution = 3,
  ClassClassification = 4,
  PolicyRule = 5,
  TopologyEvidence = 6,
  SloContract = 7,
  RouteDecision = 8,
  ModelGeneration = 9,
  StateGeneration = 10,
  Capacity = 11,
  Congestion = 12,
  BulkIsolation = 13,
  StarvationGuard = 14,
  Deadline = 15,
  DeferState = 16,
  FlowAccounting = 17,
  TerminalState = 18,
  TransferBinding = 19,
  Count = 20,
};

}  // namespace itf

#endif  // ITF_EXPLANATION_RULE_HPP
