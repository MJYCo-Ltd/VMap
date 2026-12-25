#include "FlatAbility.h"

int CFlatAbility::AddHole(const FlatArea& flatArea)
{
    int index = -1;
    {
        std::lock_guard<std::mutex> lock(m_abilityMutex);
        if(m_holes.size() >= 10)
        {
            return -1;
        }
        for(int candidate = 0; candidate < 10; ++candidate)
        {
            if(m_holes.find(candidate) == m_holes.end())
            {
                m_holes.emplace(candidate, flatArea);
                index = candidate;
                break;
            }
        }
    }
    if(index >= 0)
    {
        NotifyNode();
    }
    return index;
}

std::map<int, FlatArea> CFlatAbility::Holes() const
{
    std::lock_guard<std::mutex> lock(m_abilityMutex);
    return m_holes;
}

bool CFlatAbility::RemoveHole(int nIndex)
{
    {
        std::lock_guard<std::mutex> lock(m_abilityMutex);
        if(m_holes.erase(nIndex) == 0)
        {
            return false;
        }
    }
    NotifyNode();
    return true;
}
