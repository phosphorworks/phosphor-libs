// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

/**
 * @file PhosphorRules.h
 * @brief Umbrella header for the phosphor-rules library.
 *
 * phosphor-rules is the generic window and context rule engine. It ships no
 * action vocabulary: the owner of each action registers it. It provides:
 *
 *   - MatchTypes        — Field / Operator enums + strict string conversion
 *   - FieldRegistry     — the match fields that a consumer registers
 *   - WindowQuery       — the attribute bag an expression is evaluated against
 *   - MatchExpression   — the composable leaf/composite predicate tree
 *   - RuleAction        — pluggable slot-based action descriptors, the
 *                         registry and the evaluator scopes
 *   - Rule        — { id, name, enabled, priority, match, actions, managed }
 *   - RuleSet     — ordered collection; revision counter; (de)serialization
 *   - CompiledRuleTable — flat rule bytecode, ResolvedActions, and RuleMatchCache
 *   - RuleEvaluator     — descending-priority resolution + match cache
 *   - RuleStore   — QObject persistent store over rules.json
 *   - IdentityKey       — length-prefixed key encoder (UUIDv5 namespace
 *                         derivation, dedup keys)
 *   - RuleLogging — Q_DECLARE_LOGGING_CATEGORY re-exports for
 *                         header-only consumers
 *
 * The only QObject is RuleStore (Qt6::Core only). No QML, no D-Bus —
 * those belong to the consumers.
 */

#include "CompiledRuleTable.h"
#include "FieldRegistry.h"
#include "IdentityKey.h"
#include "MatchExpression.h"
#include "MatchTypes.h"
#include "RuleAction.h"
#include "RuleEvaluator.h"
#include "WindowQuery.h"
#include "Rule.h"
#include "RuleLogging.h"
#include "RuleSet.h"
#include "RuleStore.h"
