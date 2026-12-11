#pragma once
#include <chrono>
#include <ctime>
#include <format>
#include <string>
#include <utility>

namespace klib {

class Time {
private:
    int seconds_{0};
    int minutes_{0};
    int hours_{0};

public:
    Time() = default;
    Time(int s, int m, int h) : seconds_(s), minutes_(m), hours_(h) {}

    // Fábricas estáticas (C++ moderno)
    static Time fromSeconds(int total_seconds) {
        int h = total_seconds / 3600;
        total_seconds %= 3600;
        int m = total_seconds / 60;
        int s = total_seconds % 60;
        return Time(s, m, h);
    }

    static Time fromCompact(long compact) {
        int h = static_cast<int>(compact / 10000);
        int m = static_cast<int>((compact % 10000) / 100);
        int s = static_cast<int>(compact % 100);
        return Time(s, m, h);
    }

    // Getters const
    int seconds() const { return seconds_; }
    int minutes() const { return minutes_; }
    int hours() const { return hours_; }
    int compact() const { return seconds_ + 100 * minutes_ + 10000 * hours_; }

    // Setters
    void set(int s, int m, int h) { seconds_ = s; minutes_ = m; hours_ = h; }
    void setSeconds(int s) { seconds_ = s; }
    void setMinutes(int m) { minutes_ = m; }
    void setHours(int h) { hours_ = h; }

    std::string toString() const {
        return std::format("{:02}:{:02}:{:02}", hours_, minutes_, seconds_);
    }
};

class Date {
private:
    int day_{1};
    int month_{1};
    int year_{1970};

public:
    Date() = default;
    Date(int d, int m, int y) : day_(d), month_(m), year_(y) {}

    static Date fromCompact(long compact) {
        int y = static_cast<int>(compact / 10000);
        int m = static_cast<int>((compact % 10000) / 100);
        int d = static_cast<int>(compact % 100);
        return Date(d, m, y);
    }

    int day() const { return day_; }
    int month() const { return month_; }
    int year() const { return year_; }
    int compact() const { return day_ + 100 * month_ + 10000 * year_; }

    void set(int d, int m, int y) { day_ = d; month_ = m; year_ = y; }
    void setDay(int d) { day_ = d; }
    void setMonth(int m) { month_ = m; }
    void setYear(int y) { year_ = y; }

    std::string toString() const {
        return std::format("{:02}/{:02}/{:04}", day_, month_, year_);
    }
};

class Instant : public Time, public Date {
private:
    long long timestamp_compact_{0};
    std::string label_;

    void updateCompact() {
        timestamp_compact_ = static_cast<long long>(Time::compact()) +
                             static_cast<long long>(Date::compact()) * 1000000LL;
    }

public:
    Instant(int s, int m, int h, int d, int mo, int y, std::string label = "")
        : Time(s, m, h), Date(d, mo, y), label_(std::move(label)) {
        updateCompact();
    }

    static Instant now(std::string label = "ahora") {
        std::time_t t = std::time(nullptr);
        std::tm* tm_now = std::localtime(&t);
        return Instant(
            tm_now->tm_sec,
            tm_now->tm_min,
            tm_now->tm_hour,
            tm_now->tm_mday,
            tm_now->tm_mon + 1,
            tm_now->tm_year + 1900,
            std::move(label)
        );
    }

    long long compact() const { return timestamp_compact_; }
    const std::string& label() const { return label_; }
    void setLabel(std::string label) { label_ = std::move(label); }

    std::string toString() const {
        return std::format("::#M#::{}::{}::#M#:: ({})", Date::toString(), Time::toString(), label_);
    }
};

} // namespace klib
