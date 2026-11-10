/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Types.h>

namespace Requests {

// Bounded terminal status for the opt-in CNAME observation contract. This does not
// indicate that a request was blocked or that an alias affected its destination.
enum class CnameObservationOutcome : u8 {
    Candidate,
    NoCandidate,
    CacheHit,
    ProxySkipped,
    AlternativeServiceSkipped,
    TimedOut,
    Canceled,
    Transferred,
    Failed,
    ResourceSubstitutionSkipped,
    CacheOnlyMiss,
};

constexpr bool is_valid_cname_observation_outcome(CnameObservationOutcome outcome)
{
    switch (outcome) {
    case CnameObservationOutcome::Candidate:
    case CnameObservationOutcome::NoCandidate:
    case CnameObservationOutcome::CacheHit:
    case CnameObservationOutcome::ProxySkipped:
    case CnameObservationOutcome::AlternativeServiceSkipped:
    case CnameObservationOutcome::TimedOut:
    case CnameObservationOutcome::Canceled:
    case CnameObservationOutcome::Transferred:
    case CnameObservationOutcome::Failed:
    case CnameObservationOutcome::ResourceSubstitutionSkipped:
    case CnameObservationOutcome::CacheOnlyMiss:
        return true;
    }
    return false;
}

}
