// This PC's resources: CPU use, effective clock (as Task Manager shows it), memory, temperature,
// uptime. Windows only (PDH counters); elsewhere sample() returns ok = false.
#pragma once

#include <QString>

struct PcStats {
    bool ok = false;
    int threads = 0;
    double cpuPercent = -1;     // % Processor Utility, _Total
    double clockMHz = -1;       // base clock x % Processor Performance
    double baseMHz = -1;
    double memTotalGB = -1, memAvailGB = -1;
    double tempC = -1;          // ACPI thermal zone (not the core sensor); -1 if none
    qint64 uptimeS = -1;
};

class PcSampler {
public:
    PcSampler();
    ~PcSampler();
    PcSampler(const PcSampler &) = delete;
    PcSampler &operator=(const PcSampler &) = delete;
    PcStats sample();   // call every second or two: rates need two samples

private:
    struct Impl;
    Impl *d_;
};
