#pragma once

#include "../core/platform.hpp"

#include <chrono>
#include <cstdint>
#include <ctime>
#include <format>
#include <string>
#include <utility>

namespace vork::sys {

class Time {
private:
    int seconds_{0};
    int minutes_{0};
    int hours_{0};

public:
    constexpr Time() noexcept = default;
    constexpr Time(int s, int m, int h) noexcept : seconds_(s), minutes_(m), hours_(h) {}

    [[nodiscard]] static constexpr Time fromSeconds(int total_seconds) noexcept {
        int h = total_seconds / 3600;
        total_seconds %= 3600;
        int m = total_seconds / 60;
        int s = total_seconds % 60;
        return Time(s, m, h);
    }

    [[nodiscard]] static constexpr Time fromCompact(long compact) noexcept {
        int h = static_cast<int>(compact / 10000);
        int m = static_cast<int>((compact % 10000) / 100);
        int s = static_cast<int>(compact % 100);
        return Time(s, m, h);
    }

    [[nodiscard]] constexpr int seconds() const noexcept { return seconds_; }
    [[nodiscard]] constexpr int minutes() const noexcept { return minutes_; }
    [[nodiscard]] constexpr int hours() const noexcept { return hours_; }
    [[nodiscard]] constexpr int compact() const noexcept {
        return seconds_ + 100 * minutes_ + 10000 * hours_;
    }

    constexpr void set(int s, int m, int h) noexcept { seconds_ = s; minutes_ = m; hours_ = h; }
    constexpr void setSeconds(int s) noexcept { seconds_ = s; }
    constexpr void setMinutes(int m) noexcept { minutes_ = m; }
    constexpr void setHours(int h) noexcept { hours_ = h; }

    [[nodiscard]] std::string toString() const {
        return std::format("{:02}:{:02}:{:02}", hours_, minutes_, seconds_);
    }
};

class Date {
private:
    int day_{1};
    int month_{1};
    int year_{1970};

public:
    constexpr Date() noexcept = default;
    constexpr Date(int d, int m, int y) noexcept : day_(d), month_(m), year_(y) {}

    [[nodiscard]] static constexpr Date fromCompact(long compact) noexcept {
        int y = static_cast<int>(compact / 10000);
        int m = static_cast<int>((compact % 10000) / 100);
        int d = static_cast<int>(compact % 100);
        return Date(d, m, y);
    }

    [[nodiscard]] constexpr int day() const noexcept { return day_; }
    [[nodiscard]] constexpr int month() const noexcept { return month_; }
    [[nodiscard]] constexpr int year() const noexcept { return year_; }
    [[nodiscard]] constexpr int compact() const noexcept {
        return day_ + 100 * month_ + 10000 * year_;
    }

    constexpr void set(int d, int m, int y) noexcept { day_ = d; month_ = m; year_ = y; }
    constexpr void setDay(int d) noexcept { day_ = d; }
    constexpr void setMonth(int m) noexcept { month_ = m; }
    constexpr void setYear(int y) noexcept { year_ = y; }

    [[nodiscard]] std::string toString() const {
        return std::format("{:02}/{:02}/{:04}", day_, month_, year_);
    }
};

class Instant : public Time, public Date {
private:
    long long timestamp_compact_{0};
    std::string label_;

    constexpr void updateCompact() noexcept {
        timestamp_compact_ = static_cast<long long>(Time::compact()) +
                             static_cast<long long>(Date::compact()) * 1000000LL;
    }

public:
    Instant(int s, int m, int h, int d, int mo, int y, std::string label = "")
        : Time(s, m, h), Date(d, mo, y), label_(std::move(label)) {
        updateCompact();
    }

    // Direct bridge from the VorCore chronological axis (nanoseconds)
    [[nodiscard]] static Instant fromEpochNs(int64_t epoch_ns, std::string label = "") {
        const std::time_t t = static_cast<std::time_t>(epoch_ns / 1'000'000'000LL);
        std::tm tm_buf{};
        if (!platform::localtime_safe(t, tm_buf)) {
            return Instant(0, 0, 0, 1, 1, 1970, std::move(label));
        }
        return Instant(
            tm_buf.tm_sec,
            tm_buf.tm_min,
            tm_buf.tm_hour,
            tm_buf.tm_mday,
            tm_buf.tm_mon + 1,
            tm_buf.tm_year + 1900,
            std::move(label)
        );
    }

    [[nodiscard]] static Instant now(std::string label = "now") {
        const auto now_tp = std::chrono::system_clock::now();
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            now_tp.time_since_epoch()).count();
        return fromEpochNs(ns, std::move(label));
    }

    [[nodiscard]] constexpr long long compact() const noexcept { return timestamp_compact_; }
    [[nodiscard]] const std::string& label() const noexcept { return label_; }
    void setLabel(std::string label) { label_ = std::move(label); }

    [[nodiscard]] std::string toString() const {
        return std::format("::#M#::{}::{}::#M#:: ({})", Date::toString(), Time::toString(), label_);
    }
};

} // namespace vork::sys

// Backward-compatibility aliases for Instant and Date; sys::Time remains under vork::sys
// because vork::Time is the math temporal manifold (Time<M>).
namespace vork {
using sys::Date;
using sys::Instant;
} // namespace vork
