/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

//! @file partitions.h
//! The partitions of the board's flash. A partition called X has PART_X for the partition
//! functions, and PART_X_OFFSET and PART_X_SIZE for constant expressions. A board that does not
//! have a partition does not define them. Boards with a devicetree take them from its
//! fixed-partitions node, the others from a layout below.

#include <pbl/drivers/flash/partition.h>

// The stock layouts of the Pebble Time and Pebble 2 come first: the unit tests define a default
// layout too.
#ifdef CONFIG_FLASH_LAYOUT_SNOWY
#include "partitions_snowy.h"
#elifdef CONFIG_FLASH_LAYOUT_SILK
#include "partitions_silk.h"
#elifdef CONFIG_FLASH_LAYOUT_TINTIN
#include "partitions_tintin.h"
#elifdef CONFIG_BOARD_PARTITIONS_DT
#include <devicetree/partitions.h>
#elifdef CONFIG_BOARD_PARTITIONS_DUAL_SLOT
#include "partitions_dual_slot.h"
#elifdef CONFIG_BOARD_PARTITIONS_SINGLE_SLOT
#include "partitions_single_slot.h"
#endif
