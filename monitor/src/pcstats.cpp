#include "pcstats.h"

#ifdef _WIN32
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <algorithm>
#include <vector>

struct PcSampler::Impl {
    PDH_HQUERY q = nullptr;
    PDH_HCOUNTER util = nullptr, perf = nullptr, temp = nullptr;
    double baseMHz = -1;
};

PcSampler::PcSampler() : d_(new Impl)
{
    if (PdhOpenQueryW(nullptr, 0, &d_->q) != ERROR_SUCCESS) {
        d_->q = nullptr;
        return;
    }
    // English counter names work whatever the display language
    PdhAddEnglishCounterW(d_->q, L"\\Processor Information(_Total)\\% Processor Utility", 0, &d_->util);
    PdhAddEnglishCounterW(d_->q, L"\\Processor Information(_Total)\\% Processor Performance", 0, &d_->perf);
    if (PdhAddEnglishCounterW(d_->q, L"\\Thermal Zone Information(*)\\Temperature", 0, &d_->temp) != ERROR_SUCCESS)
        d_->temp = nullptr;
    PdhCollectQueryData(d_->q);
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &k) ==
        ERROR_SUCCESS) {
        DWORD mhz = 0, sz = sizeof(mhz);
        if (RegQueryValueExW(k, L"~MHz", nullptr, nullptr, reinterpret_cast<LPBYTE>(&mhz), &sz) == ERROR_SUCCESS)
            d_->baseMHz = mhz;
        RegCloseKey(k);
    }
}

PcSampler::~PcSampler()
{
    if (d_->q) PdhCloseQuery(d_->q);
    delete d_;
}

static double value(PDH_HCOUNTER c)
{
    PDH_FMT_COUNTERVALUE v;
    if (c && PdhGetFormattedCounterValue(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, nullptr, &v) == ERROR_SUCCESS &&
        v.CStatus == ERROR_SUCCESS)
        return v.doubleValue;
    return -1;
}

PcStats PcSampler::sample()
{
    PcStats s;
    s.ok = true;
    s.threads = static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    s.uptimeS = static_cast<qint64>(GetTickCount64() / 1000);
    MEMORYSTATUSEX m;
    m.dwLength = sizeof(m);
    if (GlobalMemoryStatusEx(&m)) {
        s.memTotalGB = m.ullTotalPhys / 1073741824.0;
        s.memAvailGB = m.ullAvailPhys / 1073741824.0;
    }
    s.baseMHz = d_->baseMHz;
    if (d_->q && PdhCollectQueryData(d_->q) == ERROR_SUCCESS) {
        s.cpuPercent = value(d_->util);
        const double p = value(d_->perf);
        if (p >= 0 && d_->baseMHz > 0) s.clockMHz = d_->baseMHz * p / 100.0;
        if (d_->temp) {
            // the hottest thermal zone, in kelvin
            DWORD size = 0, count = 0;
            if (PdhGetFormattedCounterArrayW(d_->temp, PDH_FMT_DOUBLE, &size, &count, nullptr) == PDH_MORE_DATA) {
                std::vector<unsigned char> buf(size);
                auto *items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(buf.data());
                if (PdhGetFormattedCounterArrayW(d_->temp, PDH_FMT_DOUBLE, &size, &count, items) == ERROR_SUCCESS)
                    for (DWORD i = 0; i < count; ++i)
                        if (items[i].FmtValue.CStatus == ERROR_SUCCESS && items[i].FmtValue.doubleValue > 200)
                            s.tempC = std::max(s.tempC, items[i].FmtValue.doubleValue - 273.15);
            }
        }
    }
    return s;
}

#else

struct PcSampler::Impl {};
PcSampler::PcSampler() : d_(new Impl) {}
PcSampler::~PcSampler() { delete d_; }
PcStats PcSampler::sample() { return PcStats(); }

#endif
