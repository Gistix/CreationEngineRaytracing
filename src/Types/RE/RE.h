#pragma once

#include "PCH.h"

#include "TriShapeDX12.h"
#include "BGSObjectBlock.h"

#if defined(SKYRIM)
#	include "CellAttachDetachEvent.h"
#	include "BSTHashMap.h"
#	include "GrassTypeKey.h"
#	include "GrassInstanceData.h"
#	include "BSTriShape.h"
#elif defined(FALLOUT4)
#	include "Fallout4/BSPrecomputedVisibility.h"
#endif