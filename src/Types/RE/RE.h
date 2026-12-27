#pragma once

#include "PCH.h"

#include "TriShapeDX12.h"
#include "BGSObjectBlock.h"
#include "GrassInstanceData.h"

#if defined(SKYRIM)
#	include "CellAttachDetachEvent.h"
#	include "BSTHashMap.h"
#	include "GrassTypeKey.h"
#	include "BSTriShape.h"
#elif defined(FALLOUT4)
#	include "BSMultiStreamInstanceTriShape.h"
#endif