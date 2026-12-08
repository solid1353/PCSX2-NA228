// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/Pad/PadBase.h"
#include "StateDigest.h"

PadBase::PadBase(u8 unifiedSlot, size_t ejectTicks)
{
	this->unifiedSlot = unifiedSlot;
	this->ejectTicks = ejectTicks;
}

PadBase::~PadBase() = default;

void PadBase::SoftReset()
{
	commandBytesReceived = 1;
}

void PadBase::FullReset()
{
	this->isInConfig = false;
	this->currentMode = Pad::Mode::DIGITAL;
}

void PadBase::DigestSaved(StateDigest& digest) const
{
	digest.AddValue(unifiedSlot);
	digest.AddValue(isInConfig);
	digest.AddValue(currentMode);
	digest.AddValue(currentCommand);
	digest.AddValue(commandBytesReceived);
}

void PadBase::DigestInputs(StateDigest& digest) const
{
	digest.AddValue(rawInputs);
	digest.AddValue(ejectTicks);
}

bool PadBase::Freeze(StateWrapper& sw)
{
	if (!sw.DoMarker("PadBase"))
		return false;

	// Protected PadBase members
	sw.Do(&unifiedSlot);
	sw.Do(&isInConfig);
	sw.Do(&currentMode);
	sw.Do(&currentCommand);
	sw.Do(&commandBytesReceived);
	return !sw.HasError();
}
