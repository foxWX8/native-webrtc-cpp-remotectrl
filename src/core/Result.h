#pragma once

#include <string>
#include <utility>

namespace remote::core {

struct Error
{
    std::string code;
    std::string message;
};

template <typename T>
class Result
{
public:
    static Result ok(T value)
    {
        Result r;
        r.ok_ = true;
        r.value_ = std::move(value);
        return r;
    }

    static Result err(std::string code, std::string message)
    {
        Result r;
        r.ok_ = false;
        r.error_ = {std::move(code), std::move(message)};
        return r;
    }

    bool isOk() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }

    const T &value() const & { return value_; }
    T &value() & { return value_; }
    T &&value() && { return std::move(value_); }
    const Error &error() const noexcept { return error_; }

private:
    bool ok_ = false;
    T value_{};
    Error error_{};
};

template <>
class Result<void>
{
public:
    static Result ok()
    {
        Result r;
        r.ok_ = true;
        return r;
    }

    static Result err(std::string code, std::string message)
    {
        Result r;
        r.ok_ = false;
        r.error_ = {std::move(code), std::move(message)};
        return r;
    }

    bool isOk() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }
    const Error &error() const noexcept { return error_; }

private:
    bool ok_ = false;
    Error error_{};
};

} // namespace remote::core
