#pragma once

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
    }
