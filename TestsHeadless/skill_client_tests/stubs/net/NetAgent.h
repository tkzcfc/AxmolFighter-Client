#pragma once

#include "net/NetErr.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace net
{
namespace detail
{
template <typename T> struct FirstArg;
template <typename C, typename R, typename A, typename... Rest>
struct FirstArg<R (C::*)(A, Rest...) const> { using type = A; };
template <typename C, typename R, typename A, typename... Rest>
struct FirstArg<R (C::*)(A, Rest...)> { using type = A; };
}

// 保留 protobuf 编解码和异步时序，仅替换 socket/时钟。
class NetAgent
{
public:
    struct Pending
    {
        uint16_t messageId = 0;
        std::string payload;
        std::function<void(const std::string*, std::string_view)> deliver;
    };
    inline static std::deque<Pending> pending;
    inline static bool unavailable = false;
    inline static bool synchronousFailure = false;
    virtual ~NetAgent() = default;

    template <typename ReqT, typename Callback>
    int32_t call(const ReqT& req, Callback callback, float = 10.0f)
    {
        using Arg = typename detail::FirstArg<decltype(&Callback::operator())>::type;
        using Resp = std::remove_cv_t<std::remove_pointer_t<Arg>>;
        if (synchronousFailure)
        {
            callback(nullptr, NET_ERR_SERIALIZE_FAILED);
            return 0;
        }
        if (unavailable)
            return 0;
        Pending request;
        request.messageId = static_cast<uint16_t>(ReqT::Id);
        req.SerializeToString(&request.payload);
        request.deliver = [callback = std::move(callback)](const std::string* payload, std::string_view error) mutable {
            if (!payload)
            {
                callback(nullptr, error);
                return;
            }
            Resp response;
            if (!response.ParseFromString(*payload))
                callback(nullptr, "decode failed");
            else
                callback(&response, {});
        };
        pending.push_back(std::move(request));
        return static_cast<int32_t>(pending.size());
    }

    template <typename ReqT, typename Callback>
    int32_t callForSave(const ReqT& req, Callback callback, float timeout = 10.0f)
    {
        if (unavailable)
            return 0;
        return call(req, std::move(callback), timeout);
    }

    static Pending take()
    {
        auto request = std::move(pending.front());
        pending.pop_front();
        return request;
    }
    template <typename Resp>
    static void respond(const Pending& request, const Resp& response)
    {
        const auto data = response.SerializeAsString();
        request.deliver(&data, {});
    }
};
}
