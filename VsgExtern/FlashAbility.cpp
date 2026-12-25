#include "FlashAbility.h"

void CFlashAbility::FlashStatusChanged()
{
    NotifyNode();
}

void CFlashAbility::FlashColorChanged()
{
    NotifyNode();
}

void CFlashAbility::FlashFlashChanged()
{
    NotifyNode();
}
