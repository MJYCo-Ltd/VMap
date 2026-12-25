#pragma once

#include <Inner/ILoadResource.h>
#include <mutex>

#define VMAP_ALWAYS_ON_TOP \
    void AlwasOnTop(bool bOpen) override \
    { \
        { \
            std::lock_guard<std::mutex> lock(m_propertyMutex); \
            if(m_bShowTop == bOpen) \
            { \
                return; \
            } \
            m_bShowTop = bOpen; \
        } \
        ShowTopChanged(); \
    } \
    void MergeStateSet(unsigned uState) override \
    { \
        if((uState & DEPTH_TEST_OFF) != 0) \
        { \
            AlwasOnTop(true); \
        } \
    } \
    void RemoveStateSet(unsigned uState) override \
    { \
        if((uState & DEPTH_TEST_OFF) != 0) \
        { \
            AlwasOnTop(false); \
        } \
    } \
    unsigned StateSet() override \
    { \
        unsigned bits = IsAlwasOnTop() ? static_cast<unsigned>(DEPTH_TEST_OFF) : 0u; \
        bits |= NodeAbilityBits(); \
        return bits; \
    }
